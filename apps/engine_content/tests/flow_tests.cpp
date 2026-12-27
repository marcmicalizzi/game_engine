// `engine-content flow` end to end (docs/subsystems/channels.md, "The cook", "The fixture"; roadmap
// W120): the fixture written as a scene, then its three channels solved again by `flow solve` as
// an author's lines — points and a discharge, on the ground the scene draws through the tiles
// provider — and held to the fixture's own stations, which come from the closed forms.
#include <core/json/json.h>
#include <core/platform/process.h>
#include <foundation/io/vfs.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <cmath>
#include <string>
#include <vector>

#if ENGINE_CONTENT_CHANNELS && ENGINE_CONTENT_TILESET
#include <domain/tileset/tileset.h>
#endif

using namespace engine;

#if ENGINE_CONTENT_CHANNELS && ENGINE_CONTENT_TILESET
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
f64 number(const JsonValue& v) {
  f64 out = 0;
  REQUIRE(v.get_f64(out));
  return out;
}
}  // namespace
#endif

TEST_CASE("engine-content flow: the fixture, solved again as an author's lines, is the fixture") {
#if !ENGINE_CONTENT_CHANNELS || !ENGINE_CONTENT_TILESET
  MESSAGE("no channels capability or tiles ground provider in this configuration");
#else
  test::TempDir tmp("flow_fixture_cmd");
  REQUIRE(tmp.ok());
  const std::string dir = tmp.file("fixture");
  const auto made = run({"flow", "fixture", dir});
  REQUIRE_MESSAGE(made.code == 0, made.text);
  CHECK(made.text.find("\"stations\":[6,12,11]") != std::string::npos);
  std::string text;
  JsonValue scene;
  REQUIRE(io::read_file(dir + "/scene.json", text) == io::Status::Ok);
  REQUIRE(parse_json(text, scene).ok);
  const JsonValue& fixture = *scene.find("water_channels");
  REQUIRE(fixture.size() == 3);

  // n = 0.04 held, as the fixture is derived; the lattice is the heightfield's own quarter metre.
  const auto solved = run({"flow", "solve", dir + "/scene.json", tmp.file("flow.json"), "--ddc",
                           tmp.file("ddc"), "--resistance", "manning", "--reach", "6"});
  REQUIRE_MESSAGE(solved.code == 0, solved.text);
  CHECK(solved.text.find("\"authored_lines\":3") != std::string::npos);
  CHECK(solved.text.find("\"lattice_m\":0.25") != std::string::npos);
  CHECK(solved.text.find("\"falls\":1") != std::string::npos);
  CHECK(solved.text.find("\"jumps\":1") != std::string::npos);
  CHECK(solved.text.find("\"other\":0") != std::string::npos);
  CHECK(solved.text.find("\"head\":0") != std::string::npos);
  // No planner's link is here to run inside a larger one's flood bed (W450).
  CHECK(solved.text.find("\"in_beds\":{") != std::string::npos);
  CHECK(solved.text.find("inside the flood bed of") == std::string::npos);
  JsonValue out;
  REQUIRE(io::read_file(tmp.file("flow.json"), text) == io::Status::Ok);
  REQUIRE(parse_json(text, out).ok);
  const JsonValue& blocks = *out.find("water_channels");
  REQUIRE(blocks.size() == 3);
  for (u32 k = 0; k < 3; ++k) {
    const JsonValue& mine = blocks[k];
    const JsonValue& theirs = fixture[k];
    CAPTURE(theirs.find("name")->as_string());
    CHECK(mine.find("name")->as_string() == theirs.find("name")->as_string());
    const JsonValue& points = *mine.find("points");
    const JsonValue& flags = *mine.find("flags");
    const JsonValue& want_points = *theirs.find("points");
    const JsonValue& want_flags = *theirs.find("flags");
    // The same discontinuities and controls, in order.
    std::vector<u32> got, want;
    for (u32 i = 0; i < flags.size(); ++i)
      if (number(flags[i]) != 0) got.push_back(static_cast<u32>(number(flags[i])));
    for (u32 i = 0; i < want_flags.size(); ++i)
      if (number(want_flags[i]) != 0) want.push_back(static_cast<u32>(number(want_flags[i])));
    CHECK(got == want);
    // The level at each of the fixture's stations that is a place the solve also keeps: the
    // ends, and every flagged station but the jump's two (which stand where each solve found
    // the jump, 5 mm apart).
    const u32 n = static_cast<u32>(points.size()), m = static_cast<u32>(want_points.size());
    CHECK(number(points[0][1]) == doctest::Approx(number(want_points[0][1])).epsilon(2e-4));
    CHECK(number(points[n - 1][1]) == number(want_points[m - 1][1]));
    for (u32 i = 0; i < m; ++i) {
      const u32 f = static_cast<u32>(number(want_flags[i]));
      if (f == 0 || (f & 24u) != 0) continue;
      bool found = false;
      for (u32 j = 0; j < n && !found; ++j)
        if (static_cast<u32>(number(flags[j])) == f &&
            std::fabs(number(points[j][0]) - number(want_points[i][0])) < 1e-6) {
          found = true;
          CHECK(std::fabs(number(points[j][1]) - number(want_points[i][1])) <= 0.002);
        }
      CHECK(found);
    }
  }
#endif
}

TEST_CASE("engine-content flow: the cook says which body that fills a load would refuse") {
#if !ENGINE_CONTENT_CHANNELS || !ENGINE_CONTENT_TILESET
  MESSAGE("no channels capability or tiles ground provider in this configuration");
#else
  // The fixture's pool is a hollow 17 m long with its floor at 8.7 m and its lowest rim at 9.7 m
  // (W122; channels.md, "Hollows"). Three bodies that fill, all inside the pool's own outline: one
  // that holds a level of 9 m, one whose extent the same level passes (what the water refuses a
  // scene for: the level spills out of what it was given), and one seeded on the dry bank.
  test::TempDir tmp("flow_fills_cmd");
  REQUIRE(tmp.ok());
  const std::string dir = tmp.file("fixture");
  const auto made = run({"flow", "fixture", dir});
  REQUIRE_MESSAGE(made.code == 0, made.text);
  std::string text;
  JsonValue scene;
  REQUIRE(io::read_file(dir + "/scene.json", text) == io::Status::Ok);
  REQUIRE(parse_json(text, scene).ok);
  JsonValue& water = *scene.find("water");
  for (
      const char* body :
      {R"({"name":"held","level_m":9.0,"shape":{"fill":{"seed":[68,9,0],"max_extent_m":30}}})",
       R"({"name":"narrow","level_m":9.0,"shape":{"fill":{"seed":[68,9,0],"max_extent_m":4}}})",
       R"({"name":"on the bank","level_m":9.0,"shape":{"fill":{"seed":[68,9,12],"max_extent_m":4}}})"}) {
    JsonValue block;
    REQUIRE(parse_json(body, block).ok);
    water.push_back(std::move(block));
  }
  // What stands in the water (W122; channels.md, "What stands in the water"): three instances of
  // the scene's own, one on the pool's floor, one on its dry bank where the third body's seed
  // stands, one far up the reach. The first is counted and listed under the body that holds.
  JsonValue instances = JsonValue::array();
  for (const char* placed :
       {R"({"mesh":0,"name":"in the pool","translation":[68,8.7,0]})",
        R"({"mesh":0,"translation":[68,9.7,12]})", R"({"mesh":0,"translation":[20,0,0]})"}) {
    JsonValue block;
    REQUIRE(parse_json(placed, block).ok);
    instances.push_back(std::move(block));
  }
  scene.set("instances", std::move(instances));
  JsonWriteOptions flat;
  flat.pretty = false;
  REQUIRE(io::write_file_atomic(dir + "/scene-fills.json", write_json(scene, flat)) ==
          io::Status::Ok);
  const auto solved = run({"flow", "solve", dir + "/scene-fills.json", tmp.file("flow.json"),
                           "--ddc", tmp.file("ddc"), "--resistance", "manning", "--reach", "6",
                           "--under-water", tmp.file("under.json")});
  REQUIRE_MESSAGE(solved.code == 0, solved.text);
  CHECK(solved.text.find("1 of the scene's 3 instances stand under a water body's level") !=
        std::string::npos);
  {
    // Under the first body of the scene's list that covers it (the fixture's own pool, which
    // stands over the three added here), with the depth of the ground under that body's level.
    JsonValue listed;
    REQUIRE(io::read_file(tmp.file("under.json"), text) == io::Status::Ok);
    REQUIRE(parse_json(text, listed).ok);
    CHECK(number(*listed.find("instances")) == 3);
    CHECK(number(*listed.find("under")) == 1);
    const JsonValue& under_bodies = *listed.find("bodies");
    REQUIRE(under_bodies.size() == 1);
    CHECK(number(*under_bodies[0].find("count")) == 1);
    const JsonValue& list = *under_bodies[0].find("instances");
    REQUIRE(list.size() == 1);
    CHECK(number(*list[0].find("index")) == 0);
    CHECK(list[0].find("name")->as_string() == "in the pool");
    const f64 level = number(*under_bodies[0].find("level_m"));
    CHECK(number(*list[0].find("depth_m")) == doctest::Approx(level - 8.7).epsilon(0.02));
    CHECK(number(*under_bodies[0].find("deepest_m")) == number(*list[0].find("depth_m")));
  }
  CHECK(solved.text.find("\"bodies\":3") != std::string::npos);
  CHECK(solved.text.find("\"spilling\":1") != std::string::npos);
  CHECK(solved.text.find("\"seed_dry\":1") != std::string::npos);
  // The one that holds: the pool's floor under 9 m, 17 m by about 6.6 m on a lattice of two
  // thirds of a metre.
  const usize held = solved.text.find("\"name\":\"held\"");
  REQUIRE(held != std::string::npos);
  const usize from = solved.text.rfind('{', held), to = solved.text.find('}', held);
  REQUIRE(from != std::string::npos);
  REQUIRE(to != std::string::npos);
  JsonValue one;
  REQUIRE(parse_json(solved.text.substr(from, to - from + 1), one).ok);
  CHECK(one.find("holds")->as_bool());
  CHECK(number(*one.find("nodes")) > 150);
  CHECK(number(*one.find("nodes")) < 500);
  CHECK(number(*one.find("spacing_m")) == doctest::Approx(0.667).epsilon(1e-3));
  // The two a load would refuse are named, each with the water's own reason.
  CHECK(solved.text.find("water body \"narrow\": at its level 9.000 m its fill reaches its "
                         "max_extent_m (4 m)") != std::string::npos);
  CHECK(solved.text.find("water body \"on the bank\": its fill's seed stands on ground at or "
                         "above its level") != std::string::npos);
  // The solve itself is the fixture's, as with no such body.
  CHECK(solved.text.find("\"authored_lines\":3") != std::string::npos);
  CHECK(solved.text.find("\"falls\":1") != std::string::npos);
#endif
}

TEST_CASE("engine-content flow: what a block declares decides what the cook does with it") {
#if !ENGINE_CONTENT_CHANNELS || !ENGINE_CONTENT_TILESET
  MESSAGE("no channels capability or tiles ground provider in this configuration");
#else
  test::TempDir tmp("flow_declares_cmd");
  REQUIRE(tmp.ok());
  const std::string dir = tmp.file("fixture");
  const auto made = run({"flow", "fixture", dir});
  REQUIRE_MESSAGE(made.code == 0, made.text);
  std::string text;
  JsonValue scene;
  REQUIRE(io::read_file(dir + "/scene.json", text) == io::Status::Ok);
  REQUIRE(parse_json(text, scene).ok);
  // A channels entry called "region", so the planner's links would be "region link <n>".
  JsonValue params = JsonValue::object();
  params.set("name", JsonValue("region"));
  params.set("seed", JsonValue(u64{3}));
  JsonValue lo = JsonValue::array(), hi = JsonValue::array();
  lo.push_back(JsonValue(4.0));
  lo.push_back(JsonValue(-24.0));
  hi.push_back(JsonValue(92.0));
  hi.push_back(JsonValue(24.0));
  params.set("region_min", std::move(lo));
  params.set("region_max", std::move(hi));
  JsonValue entry = JsonValue::object();
  entry.set("generator", JsonValue("channels"));
  entry.set("params", std::move(params));
  JsonValue placements = JsonValue::array();
  placements.push_back(std::move(entry));
  scene.set("placements", std::move(placements));
  JsonValue& channels = *scene.find("water_channels");
  REQUIRE(channels.size() == 3);
  // The author's own line, called what a planner's link is called: solved, whatever its name.
  channels[0].set("name", JsonValue("region link 0"));
  // Another writer's block: kept as it is.
  channels[1].set("derived_from", JsonValue("bridges culvert"));
  JsonWriteOptions flat;
  flat.pretty = false;
  const std::string theirs = write_json(channels[1], flat);
  // A description laid before W120 (a width, a depth and a slope a point, `fit`, no discharge
  // and nothing solved): read through the migration, and dropped.
  for (const char* gone :
       {"discharge_m3s", "speed_mps", "froude", "wet_left_m", "wet_right_m", "flags"})
    channels[2].as_object().erase(std::string(gone));
  JsonValue fit = JsonValue::array();
  for (u32 i = 0; i < channels[2].find("points")->size(); ++i)
    fit.push_back(JsonValue(u64{0}));
  channels[2].set("fit", std::move(fit));
  REQUIRE(io::write_file_atomic(dir + "/scene-mixed.json", write_json(scene, flat)) ==
          io::Status::Ok);

  const auto solved = run({"flow", "solve", dir + "/scene-mixed.json", tmp.file("flow.json"),
                           "--ddc", tmp.file("ddc"), "--resistance", "manning", "--reach", "6"});
  REQUIRE_MESSAGE(solved.code == 0, solved.text);
  CHECK(solved.text.find("\"authored_lines\":1") != std::string::npos);
  CHECK(solved.text.find("\"blocks_kept\":1") != std::string::npos);
  CHECK(solved.text.find("\"blocks_laid_dropped\":1") != std::string::npos);
  CHECK(solved.text.find("\"blocks_replaced\":0") != std::string::npos);
  JsonValue out;
  REQUIRE(io::read_file(tmp.file("flow.json"), text) == io::Status::Ok);
  REQUIRE(parse_json(text, out).ok);
  const JsonValue& blocks = *out.find("water_channels");
  bool author = false, other = false;
  for (u32 k = 0; k < blocks.size(); ++k) {
    const std::string name(blocks[k].find("name")->as_string());
    CHECK(name != "mouth");
    if (name == "step") {
      other = true;
      CHECK(write_json(blocks[k], flat) == theirs);
    }
    const JsonValue* from = blocks[k].find("derived_from");
    const bool declared = from != nullptr && from->is_string() && !from->as_string().empty();
    if (name == "region link 0" && !declared) {
      // (A link of the entry's own, were the planner to find one here, declares the entry.)
      author = true;
      CHECK(blocks[k].find("flags")->size() == blocks[k].find("points")->size());
    }
  }
  CHECK(author);
  CHECK(other);

  // Cooked again from its own output: the entry's blocks are replaced, never solved twice.
  JsonValue again = scene;
  again.set("water_channels", blocks);
  REQUIRE(io::write_file_atomic(dir + "/scene-again.json", write_json(again, flat)) ==
          io::Status::Ok);
  const auto twice = run({"flow", "solve", dir + "/scene-again.json", tmp.file("flow-2.json"),
                          "--ddc", tmp.file("ddc"), "--resistance", "manning", "--reach", "6"});
  REQUIRE_MESSAGE(twice.code == 0, twice.text);
  CHECK(twice.text.find("\"authored_lines\":1") != std::string::npos);
  CHECK(twice.text.find("\"blocks_kept\":1") != std::string::npos);
  JsonValue out2;
  REQUIRE(io::read_file(tmp.file("flow-2.json"), text) == io::Status::Ok);
  REQUIRE(parse_json(text, out2).ok);
  CHECK(out2.find("water_channels")->size() == blocks.size());
#endif
}

#if ENGINE_CONTENT_CHANNELS && ENGINE_CONTENT_TILESET
namespace {
// A wide river's bed for an author's line (W437; channels.md, "A bed its author names"): 70 m
// from bank to bank, falling 2 in 1,000 along +x, the same both sides of z = 0. A ripple 5 cm high
// a metre from the line, a shoal 0.3 m high at 16 m, 0.1 m at the banks' feet at 35 m; the banks
// 1:1 for 3 m and the ground past them falling away. Every corner is on the metre.
f64 wide_section(f64 d) {
  if (d <= 1.0) return 0.05 * d;
  if (d <= 2.0) return 0.05 * (2.0 - d);
  if (d <= 16.0) return 0.3 * (d - 2.0) / 14.0;
  if (d <= 30.0) return 0.3 * (30.0 - d) / 14.0;
  if (d <= 35.0) return 0.1 * (d - 30.0) / 5.0;
  return d <= 38.0 ? 0.1 + (d - 35.0) : 3.1 - 0.1 * (d - 38.0);
}
// The depth the whole bed carries `discharge` at by Manning's formula with n = 0.04, from a sum
// of this file's own over the section's corners, a metre apart.
f64 wide_depth(f64 discharge) {
  f64 lo = 0.4, hi = 3.0;
  for (u32 pass = 0; pass < 80; ++pass) {
    const f64 y = 0.5 * (lo + hi);
    f64 area = 0.0, perimeter = 0.0;
    for (f64 d = 0.0; d < 38.0 && wide_section(d) < y; d += 1.0) {
      const f64 ha = wide_section(d), hb = wide_section(d + 1.0);
      const f64 share = hb > y ? (y - ha) / (hb - ha) : 1.0;
      area += 0.5 * share * (2.0 * y - 2.0 * ha - share * (hb - ha));
      perimeter += share * std::sqrt(1.0 + (hb - ha) * (hb - ha));
    }
    const f64 radius = area / perimeter;
    const f64 carried = 2.0 * area * std::cbrt(radius * radius) * std::sqrt(0.002) / 0.04;
    (carried < discharge ? lo : hi) = y;
  }
  return 0.5 * (lo + hi);
}
// Writes that ground (or, `flat`, one level at 20 m with no bed in it) and a scene over it with one
// author's line, 110 m^3/s down its middle.
void write_wide_scene(const test::TempDir& tmp, const char* name, const char* bed_width,
                      bool flat = false) {
  tileset::Heightfield field;
  field.width = 129;
  field.height = 257;
  field.spacing_mm = 1000;
  field.origin_z_mm = -128000;
  for (u32 z = 0; z < field.height; ++z)
    for (u32 x = 0; x < field.width; ++x) {
      const f64 bed =
          20.0 - 0.002 * static_cast<f64>(x) + wide_section(std::fabs(static_cast<f64>(z) - 128.0));
      field.data.push_back(static_cast<f32>(flat ? 20.0 : bed));
    }
  std::string error;
  REQUIRE_MESSAGE(tileset::write_heightfield(tmp.file("wide.json"), field, error), error);
  const std::string scene =
      std::string(R"({"format":"engine.scene.v1","name":"wide","terrain":{"provider":"tiles",)") +
      R"("seed":1,"tiles":{"heightfield":"wide.json","cells":32,"far_levels":0}},)" +
      R"("water_channels":[{"name":"wide","points":[[4,0,0],[124,0,0]],"discharge_m3s":[110])" +
      bed_width + "}]}";
  REQUIRE(io::write_file_atomic(tmp.file(name), scene) == io::Status::Ok);
}
}  // namespace
#endif

TEST_CASE("engine-content flow: a wide river's line with its bed named is solved at its depth") {
#if !ENGINE_CONTENT_CHANNELS || !ENGINE_CONTENT_TILESET
  MESSAGE("no channels capability or tiles ground provider in this configuration");
#else
  test::TempDir tmp("flow_wide_cmd");
  REQUIRE(tmp.ok());
  write_wide_scene(tmp, "scene.json", R"(,"bed_width_m":70)");
  const auto solved = run({"flow", "solve", tmp.file("scene.json"), tmp.file("flow.json"), "--ddc",
                           tmp.file("ddc"), "--resistance", "manning"});
  REQUIRE_MESSAGE(solved.code == 0, solved.text);
  CHECK(solved.text.find("\"authored_lines\":1") != std::string::npos);
  CHECK(solved.text.find("\"short_of_flow\":0") != std::string::npos);
  CHECK(solved.text.find("written as a film") == std::string::npos);
  std::string text;
  JsonValue out;
  REQUIRE(io::read_file(tmp.file("flow.json"), text) == io::Status::Ok);
  REQUIRE(parse_json(text, out).ok);
  const JsonValue& blocks = *out.find("water_channels");
  REQUIRE(blocks.size() == 1);
  // The bed its author named is still on the block, and the river stands at its own depth over
  // the shoals, to both banks (35 m and the depth over their feet, 1:1).
  REQUIRE(blocks[0].find("bed_width_m") != nullptr);
  CHECK(number(*blocks[0].find("bed_width_m")) == 70.0);
  const f64 want = wide_depth(110.0);
  const JsonValue& depth = *blocks[0].find("depth_m");
  const JsonValue& left = *blocks[0].find("wet_left_m");
  const JsonValue& right = *blocks[0].find("wet_right_m");
  REQUIRE(depth.size() >= 2);
  for (u32 i = 0; i < depth.size(); ++i) {
    CAPTURE(i);
    CHECK(std::fabs(number(depth[i]) - want) <= 0.005);
    CHECK(std::fabs(number(left[i]) - (35.0 + want - 0.1)) <= 0.01);
    CHECK(std::fabs(number(right[i]) - (35.0 + want - 0.1)) <= 0.01);
  }

  // Cooked again from its own output, the block is the same: the line's points are its stations
  // now, and the named bed is read again.
  JsonValue scene;
  REQUIRE(io::read_file(tmp.file("scene.json"), text) == io::Status::Ok);
  REQUIRE(parse_json(text, scene).ok);
  scene.set("water_channels", blocks);
  JsonWriteOptions flat;
  flat.pretty = false;
  REQUIRE(io::write_file_atomic(tmp.file("again.json"), write_json(scene, flat)) == io::Status::Ok);
  const auto twice = run({"flow", "solve", tmp.file("again.json"), tmp.file("flow-2.json"), "--ddc",
                          tmp.file("ddc"), "--resistance", "manning"});
  REQUIRE_MESSAGE(twice.code == 0, twice.text);
  JsonValue out2;
  REQUIRE(io::read_file(tmp.file("flow-2.json"), text) == io::Status::Ok);
  REQUIRE(parse_json(text, out2).ok);
  CHECK(write_json(*out2.find("water_channels"), flat) == write_json(blocks, flat));
#endif
}

TEST_CASE("engine-content flow: a line solved to a film is named") {
#if !ENGINE_CONTENT_CHANNELS || !ENGINE_CONTENT_TILESET
  MESSAGE("no channels capability or tiles ground provider in this configuration");
#else
  test::TempDir tmp("flow_film_cmd");
  REQUIRE(tmp.ok());
  // The same river with no bed named: the ripple beside the line is its bank, 5 cm of water is
  // written where 110 m^3/s runs, and the cook says which line, how much of it and the remedy.
  write_wide_scene(tmp, "scene.json", "");
  const auto solved = run({"flow", "solve", tmp.file("scene.json"), tmp.file("flow.json"), "--ddc",
                           tmp.file("ddc"), "--resistance", "manning"});
  REQUIRE_MESSAGE(solved.code == 0, solved.text);
  CHECK(solved.text.find("\"wide\" is written as a film: ") != std::string::npos);
  CHECK(solved.text.find("name the bed's width in the block's bed_width_m") != std::string::npos);
  CHECK(solved.text.find("\"open_short_of_flow\":0") != std::string::npos);
  // The same water over level ground: no side has a bank within the 12 m read, so no shoal is the
  // cause and naming a bed is no remedy. By hand 1.29 m (critical) is written of 11.4 asked.
  test::TempDir level("flow_open_cmd");
  REQUIRE(level.ok());
  write_wide_scene(level, "scene.json", "", true);
  const auto sheet = run({"flow", "solve", level.file("scene.json"), level.file("flow.json"),
                          "--ddc", level.file("ddc"), "--resistance", "manning"});
  REQUIRE_MESSAGE(sheet.code == 0, sheet.text);
  CHECK(sheet.text.find("\"wide\" runs along an open side: ") != std::string::npos);
  CHECK(sheet.text.find("read farther with --reach") != std::string::npos);
  CHECK(sheet.text.find("\"short_of_flow\":0") != std::string::npos);
  CHECK(sheet.text.find("\"open_short_of_flow\":0") == std::string::npos);
  CHECK(sheet.text.find("written as a film") == std::string::npos);
  CHECK(sheet.text.find("bed_width_m") == std::string::npos);
  // With a bed named on that ground the section is its own, 1.5 x 20 + 4 x 1 = 34 m a side, not
  // `--reach`'s 5: the sentence gives the 34 and never advises a longer reach.
  write_wide_scene(level, "named.json", R"(,"bed_width_m":20)", true);
  const auto named = run({"flow", "solve", level.file("named.json"), level.file("named-flow.json"),
                          "--ddc", level.file("ddc"), "--resistance", "manning", "--reach", "5"});
  REQUIRE_MESSAGE(named.code == 0, named.text);
  CHECK(named.text.find("\"wide\" runs along an open side: ") != std::string::npos);
  CHECK(named.text.find("the 34 m read") != std::string::npos);
  CHECK(named.text.find("(its section is read by its bed_width_m, not by --reach)") !=
        std::string::npos);
  CHECK(named.text.find("read farther with --reach") == std::string::npos);
  CHECK(named.text.find("written as a film") == std::string::npos);
  // The fixture's three lines stand at their depths, and nothing is said of them.
  const std::string dir = tmp.file("fixture");
  const auto made = run({"flow", "fixture", dir});
  REQUIRE_MESSAGE(made.code == 0, made.text);
  const auto quiet = run({"flow", "solve", dir + "/scene.json", tmp.file("fixture.json"), "--ddc",
                          tmp.file("ddc-fixture"), "--resistance", "manning", "--reach", "6"});
  REQUIRE_MESSAGE(quiet.code == 0, quiet.text);
  CHECK(quiet.text.find("\"authored_lines\":3") != std::string::npos);
  CHECK(quiet.text.find("written as a film") == std::string::npos);
  CHECK(quiet.text.find("runs along an open side") == std::string::npos);
#endif
}
