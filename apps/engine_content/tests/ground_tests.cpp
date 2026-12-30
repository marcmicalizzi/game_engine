// engine-content ground sample end to end (G201 stage 2; docs/subsystems/apps.md, "engine-content
// ground sample"): a scene's drawn ground asked at points, through the reader's ground plan — a
// hole on the renderer's own ground, in every configuration; and where the tile-set capability is,
// a pad raised a metre on a flat heightfield, whose edge a tree's rim hangs over: the disc's drop,
// its plane and the seat a skirt needs there, the same ground uncut, and the usage refusals. And
// the tool's `--tunable` (F65), here because this answer is one a tunable changes with no device.
#include <core/json/json.h>
#include <core/platform/process.h>
#include <foundation/io/vfs.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <cmath>
#include <string>
#include <vector>

#if ENGINE_CONTENT_TILESET
#include <domain/tileset/tileset.h>
#endif

using namespace engine;

namespace {

struct Output {
  i32 exit_code = -1;
  std::string text;
};

Output run(std::vector<std::string> args, bool merge_stderr = false) {
  static const std::string exe = test::app_path(ENGINE_APP_PATH);
  std::vector<std::string_view> argv;
  argv.push_back(exe);
  for (const std::string& a : args)
    argv.push_back(a);
  platform::Process p;
  std::string error;
  Output out;
  if (!p.spawn(std::span<const std::string_view>(argv.data(), argv.size()), &error,
               merge_stderr)) {
    FAIL("cannot spawn engine-content: " << error);
    return out;
  }
  p.close_stdin();
  p.read_all(out.text);
  out.exit_code = p.wait();
  return out;
}

std::vector<JsonValue> lines(const std::string& text) {
  std::vector<JsonValue> out;
  usize at = 0;
  while (at < text.size()) {
    usize end = text.find('\n', at);
    if (end == std::string::npos) end = text.size();
    if (end > at) {
      JsonValue v;
      REQUIRE_MESSAGE(parse_json(text.substr(at, end - at), v).ok, text);
      out.push_back(v);
    }
    at = end + 1;
  }
  return out;
}

f64 number(const JsonValue& v, const char* key) {
  const JsonValue* f = v.find(key);
  f64 n = std::nan("");
  if (f != nullptr) (void)f->get_f64(n);
  return n;
}

bool flag(const JsonValue& v, const char* key) {
  const JsonValue* f = v.find(key);
  bool b = false;
  if (f != nullptr) (void)f->get_bool(b);
  return b;
}

bool write(const std::string& path, const std::string& text) {
  return io::write_file(path, text) == io::Status::Ok;
}

}  // namespace

TEST_CASE("engine-content ground sample: a hole on the renderer's own ground, and the usage") {
  const test::TempDir tmp("content_ground_hole");
  REQUIRE(tmp.ok());
  const std::string scene = tmp.file("scene.json");
  REQUIRE(write(scene, R"({"format":"engine.scene.v1","name":"hole",
    "terrain":{"size":33,"extent":16,"dune_height":0.5,
               "holes":[{"name":"pit","center":[2,0,0],"radius_m":1.5}]}})"));
  const Output out =
      run({"ground", "sample", scene, "--point", "2,0", "--point", "-6,3,0.5", "--skirt", "0.5"});
  REQUIRE_MESSAGE(out.exit_code == 0, out.text);
  const std::vector<JsonValue> got = lines(out.text);
  REQUIRE(got.size() == 3);
  CHECK(flag(got[0], "uncut") == false);
  CHECK(number(got[0], "rim_samples") == 16.0);
  CHECK(number(got[0], "grid_spacing_m") == doctest::Approx(1.0));
  // The hole's centre: a hole, and named among the kinds that cover it.
  CHECK(flag(got[1], "hole"));
  const JsonValue* kinds = got[1].find("excluded");
  REQUIRE(kinds != nullptr);
  CHECK(write_json(*kinds).find("holes") != std::string::npos);
  // Away from it: ground, a disc of sixteen samples, a seat no lower than the centre less the drop.
  CHECK_FALSE(flag(got[2], "hole"));
  const JsonValue* disc = got[2].find("disc");
  REQUIRE(disc != nullptr);
  CHECK(number(*disc, "samples") == 16.0);
  CHECK(number(*disc, "seat_m") <= number(*disc, "centre_m"));
  CHECK(std::isfinite(number(got[2], "y_m")));
  // The usage: no point, an unknown subcommand, a radius that is not a number.
  CHECK(run({"ground", "sample", scene}).exit_code == 2);
  CHECK(run({"ground", "probe", scene}).exit_code == 2);
  CHECK(run({"ground", "sample", scene, "--point", "1,2,x"}).exit_code == 2);
  CHECK(run({"ground", "sample", tmp.file("missing.json"), "--point", "0,0"}).exit_code == 1);
}

TEST_CASE("engine-content: --tunable is set before the command reads its scene") {
  // `renderer.placement.exclusion` is read as the scene's ground is planned, a few lines before
  // the plan's pool takes `renderer.load.workers`, and its answer is printed: false leaves the
  // authored hole out of what covers a point. A pool's count is printed by no command.
  const test::TempDir tmp("content_tunable_reaches");
  REQUIRE(tmp.ok());
  const std::string scene = tmp.file("scene.json");
  REQUIRE(write(scene, R"({"format":"engine.scene.v1","name":"hole",
    "terrain":{"size":33,"extent":16,"dune_height":0.5,
               "holes":[{"name":"pit","center":[2,0,0],"radius_m":1.5}]}})"));
  const Output without = run({"ground", "sample", scene, "--point", "2,0"});
  REQUIRE_MESSAGE(without.exit_code == 0, without.text);
  const std::vector<JsonValue> covered = lines(without.text);
  REQUIRE(covered.size() == 2);
  REQUIRE(flag(covered[1], "hole"));
  const auto hole_with = [&](std::vector<std::string> args) {
    const Output out = run(std::move(args));
    REQUIRE_MESSAGE(out.exit_code == 0, out.text);
    const std::vector<JsonValue> got = lines(out.text);
    REQUIRE(got.size() == 2);
    REQUIRE(got[1].find("hole") != nullptr);
    return flag(got[1], "hole");
  };
  const std::string off = "renderer.placement.exclusion=false";
  const std::string on = "renderer.placement.exclusion=true";
  // After the command's own arguments, before the command, and between them.
  CHECK_FALSE(hole_with({"ground", "sample", scene, "--point", "2,0", "--tunable", off}));
  CHECK_FALSE(hole_with({"--tunable", off, "ground", "sample", scene, "--point", "2,0"}));
  CHECK_FALSE(hole_with({"ground", "--tunable", off, "sample", scene, "--point", "2,0"}));
  // Repeated, the later value wins.
  CHECK(hole_with(
      {"ground", "sample", scene, "--tunable", off, "--point", "2,0", "--tunable", on}));
  // The load's cap changes no byte of the answer.
  const Output capped =
      run({"ground", "sample", scene, "--point", "2,0", "--tunable", "renderer.load.workers=1"});
  CHECK(capped.exit_code == 0);
  CHECK(capped.text == without.text);
}

TEST_CASE("engine-content: --tunable is refused by name on any command") {
  const test::TempDir tmp("content_tunable_refused");
  REQUIRE(tmp.ok());
  const std::string absent = tmp.file("absent.clusters");
  // `info` reads no tunable: a good one is taken in silence and the command answers as it did.
  const Output without = run({"info", absent}, true);
  REQUIRE(without.exit_code == 1);
  const Output taken = run({"info", absent, "--tunable", "renderer.load.workers=1"}, true);
  CHECK(taken.exit_code == 1);
  CHECK(taken.text == without.text);
  const Output unknown = run({"info", absent, "--tunable", "renderer.load.nothing=1"}, true);
  CHECK(unknown.exit_code == 2);
  CHECK_MESSAGE(
      unknown.text.find("engine-content: --tunable: unknown tunable 'renderer.load.nothing'") !=
          std::string::npos,
      unknown.text);
  const Output outside = run({"facts", absent, "--tunable", "renderer.load.workers=-1"}, true);
  CHECK(outside.exit_code == 2);
  CHECK_MESSAGE(outside.text.find("engine-content: --tunable: renderer.load.workers") !=
                    std::string::npos,
                outside.text);
  const Output missing = run({"info", absent, "--tunable"}, true);
  CHECK(missing.exit_code == 2);
  CHECK_MESSAGE(missing.text.find("engine-content: --tunable needs a value") != std::string::npos,
                missing.text);
  // `--version` starts no command and answers before a list is applied, so a bad name in one is
  // not refused; a flag with no value is, since the line is read whole first.
  CHECK(run({"--version", "--tunable", "renderer.load.nothing=1"}).exit_code == 0);
}

#if ENGINE_CONTENT_TILESET

TEST_CASE("engine-content ground sample: a rim over a raised pad's edge drops, and needs a seat") {
  const test::TempDir tmp("content_ground_pad");
  REQUIRE(tmp.ok());
  std::string error;
  const tileset::Heightfield field =
      tileset::synth_heightfield(tileset::SynthKind::flat, 129, 250, 0, -16000, -16000);
  REQUIRE_MESSAGE(tileset::write_heightfield(tmp.file("flat.json"), field, error), error);
  // A pad a metre high over x and z in [-4, 4], its fill faces near vertical: a bank.
  const std::string scene = tmp.file("scene.json");
  REQUIRE(write(scene, R"({"format":"engine.scene.v1","name":"pad",
    "terrain":{"size":17,"extent":16,"provider":"tiles",
      "tiles":{"heightfield":"flat.json","cells":32,"ddc":"ddc","edits":[
        {"name":"pad","mode":"Fill","outline":[[-4,1,-4],[4,1,-4],[4,1,4],[-4,1,4]],
         "fill_slope":8,"fill_m":2}]}}})"));
  const Output out = run({"ground", "sample", scene, "--point", "3.9,0,0.5", "--point", "0,0,0.5",
                          "--skirt", "0.5", "--ddc", tmp.file("ddc")});
  REQUIRE_MESSAGE(out.exit_code == 0, out.text);
  const std::vector<JsonValue> got = lines(out.text);
  REQUIRE(got.size() == 3);
  CHECK(number(got[0], "edits") == 1.0);
  // At the edge: the centre on the pad, the rim's far side on the ground a metre down.
  CHECK(number(got[1], "y_m") == doctest::Approx(1.0).epsilon(0.01));
  const JsonValue* edge = got[1].find("disc");
  REQUIRE(edge != nullptr);
  CHECK(number(*edge, "drop_m") > 0.8);
  CHECK(number(*edge, "min_m") < 0.2);
  // The seat: the lowest ground plus the skirt less the margin, under the pad's top.
  CHECK(number(*edge, "seat_m") ==
        doctest::Approx(number(*edge, "min_m") + 0.5 - 0.05).epsilon(1e-9));
  CHECK(number(*edge, "lowered_m") > 0.3);
  // In the middle: level, nothing to lower.
  const JsonValue* middle = got[2].find("disc");
  REQUIRE(middle != nullptr);
  CHECK(number(*middle, "drop_m") == doctest::Approx(0.0).epsilon(0.002));
  CHECK(number(*middle, "lowered_m") == 0.0);
  CHECK(std::fabs(number(*middle, "gx")) < 0.01);
  // The same ground before its edits: the flat heightfield, no drop anywhere.
  const Output uncut =
      run({"ground", "sample", scene, "--point", "3.9,0,0.5", "--uncut", "--ddc", tmp.file("ddc")});
  REQUIRE_MESSAGE(uncut.exit_code == 0, uncut.text);
  const std::vector<JsonValue> flat = lines(uncut.text);
  REQUIRE(flat.size() == 2);
  CHECK(flag(flat[0], "uncut"));
  CHECK(number(flat[1], "y_m") == doctest::Approx(0.0).epsilon(0.002));
}

#endif  // ENGINE_CONTENT_TILESET
