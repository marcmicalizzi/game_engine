// End to end: what engine-view does with a scene's list of water areas (roadmap W252, W312;
// docs/subsystems/water_live.md, "A mixed area"). It runs one area awake whole, so two areas that
// are not baked are refused with a sentence naming both, a live area beside a mixed one included,
// although a mixed area steps nothing yet (held as it stands; which way it should go is W312's
// question, on the roadmap); and a mixed area of a good shape is carried baked, with the one line
// that says so at the load and the summary's `tier` `mixed` with its `baked_because`, while one
// that names water of its own is refused. A build without the capability carries every area that
// is not `Live` and refuses one that is, by the registry's form of sentence.
#include "view_process.h"

#include <core/json/json.h>
#include <foundation/io/vfs.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <string>
#include <vector>

using namespace engine;

namespace {

struct Run {
  i32 exit_code = -1;
  std::string output;
};

Run run_view(const std::string& scene) {
  static const std::string exe = test::app_path(ENGINE_APP_PATH);
  const std::vector<std::string> args = {exe,         "--scene",  scene,  "--offscreen",
                                         "--frames",  "2",        "--width", "160",
                                         "--height",  "90",       "--audio", "off"};
  std::vector<std::string_view> argv;
  for (const std::string& a : args)
    argv.push_back(a);
  Run run;
  run.exit_code = view_test::run_program(
      std::span<const std::string_view>(argv.data(), argv.size()), run.output);
  return run;
}

// The summary line: the last line of output that is a JSON object.
bool summary_of(const Run& run, JsonValue& out) {
  usize end = run.output.size();
  while (end > 0) {
    usize begin = run.output.find_last_of('\n', end - 1);
    begin = begin == std::string::npos ? 0 : begin + 1;
    const std::string line = run.output.substr(begin, end - begin);
    if (!line.empty() && line[0] == '{' && parse_json(line, out).ok && out.is_object()) return true;
    if (begin == 0) break;
    end = begin - 1;
  }
  return false;
}

usize count_of(const std::string& text, const std::string& what) {
  usize n = 0;
  for (usize at = text.find(what); at != std::string::npos; at = text.find(what, at + what.size()))
    ++n;
  return n;
}

// A scene on the live-water fixture's small terrain whose `live_water` list is `areas`, written in
// the case's scratch directory. It names no material and no water body, so it loads on any checkout.
std::string scene_with(const test::TempDir& tmp, const char* name, const std::string& areas) {
  const std::string path = tmp.file(name);
  const std::string text =
      R"({"format":"engine.scene.v1","name":"live water areas (W312)",)"
      R"("terrain":{"size":65,"extent":96,"seed":1,"dune_height":0.05,"dune_wavelength":40},)"
      R"("live_water":[)" +
      areas + "]}";
  REQUIRE(io::write_file(path, text) == io::Status::Ok);
  return path;
}

// The live-water fixture's basin, and a mixed area of a good shape: no water named, its bed the
// ground's, its corner on its 0.25 m cells' grid.
constexpr const char* k_live_basin =
    R"({"name":"basin","tier":"Live","origin":[-24,0.5,-16],"size":[48,32],"cell_m":0.25,)"
    R"("manning":0.02,"water":[{"min":[0,0],"max":[12,32],"level_m":0.4}]})";
constexpr const char* k_mixed_brook =
    R"({"name":"brook","tier":"Mixed","origin":[-24,0.5,-16],"size":[48,32],"cell_m":0.25,)"
    R"("bed_from_ground":true})";
constexpr const char* k_mixed_creek =
    R"({"name":"creek","tier":"Mixed","origin":[-8,0.5,-8],"size":[16,16],"cell_m":0.5,)"
    R"("bed_from_ground":true})";

}  // namespace

// Each build's half is written in the case, never in a helper only one build calls
// (-Wunneeded-internal-declaration, linux-clang-minimal).
TEST_CASE("engine-view: two areas that are not baked are refused, naming both") {
  const test::TempDir tmp("live_water_areas_two");
  // A live area beside a mixed one, and two mixed areas.
  const Run beside = run_view(
      scene_with(tmp, "beside.json", std::string(k_live_basin) + "," + k_mixed_brook));
  const Run mixed = run_view(
      scene_with(tmp, "mixed.json", std::string(k_mixed_brook) + "," + k_mixed_creek));
  if constexpr (ENGINE_VIEW_WATER_LIVE == 0) {
    // Without the capability a live area is refused as one this build does not have, and two mixed
    // areas are carried baked (after the device: a machine with none exits 3 first).
    if (beside.exit_code != 3) {
      CHECK(beside.exit_code == 1);
      CHECK(beside.output.find("which this build does not have") != std::string::npos);
    }
    if (mixed.exit_code != 3) CHECK_MESSAGE(mixed.exit_code == 0, mixed.output);
  } else if (beside.exit_code == 3) {  // no device here (a container, a machine with no driver)
    MESSAGE("engine-view unavailable here: " << beside.output);
  } else {
    // ADR-0083 decision 6 and W252: one area awake whole, so a second that is not baked is refused
    // with both names, whether the second steps (live) or not (mixed: it is kept baked anyway).
    CHECK(beside.exit_code == 1);
    CHECK_MESSAGE(beside.output.find("names two areas that are not baked, \"basin\" and \"brook\"") !=
                      std::string::npos,
                  beside.output);
    CHECK(mixed.exit_code == 1);
    CHECK_MESSAGE(mixed.output.find("names two areas that are not baked, \"brook\" and \"creek\"") !=
                      std::string::npos,
                  mixed.output);
    CHECK(count_of(beside.output + mixed.output, "is a mixed area") == 0u);
  }
}

TEST_CASE("engine-view: a mixed area is carried baked and says so once at the load") {
  const test::TempDir tmp("live_water_areas_mixed");
  const Run kept = run_view(scene_with(tmp, "kept.json", k_mixed_brook));
  // The same area naming water of its own, which a mixed area may not (ADR-0083 decision 1).
  std::string named = k_mixed_brook;
  named.insert(named.size() - 1, R"(,"water":[{"min":[0,0],"max":[12,32],"level_m":0.4}])");
  const Run refused = run_view(scene_with(tmp, "named.json", named));
  if constexpr (ENGINE_VIEW_WATER_LIVE == 0) {
    // Carried as a baked block is, with no line and no summary block: nothing of the capability.
    if (kept.exit_code != 3) {
      CHECK_MESSAGE(kept.exit_code == 0, kept.output);
      CHECK(count_of(kept.output, "is a mixed area") == 0u);
      JsonValue summary;
      REQUIRE_MESSAGE(summary_of(kept, summary), kept.output);
      const JsonValue* block = summary.find("live_water");
      CHECK((block == nullptr || block->is_null()));
    }
    if (refused.exit_code != 3) CHECK_MESSAGE(refused.exit_code == 0, refused.output);
  } else if (kept.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << kept.output);
  } else {
    REQUIRE_MESSAGE(kept.exit_code == 0, kept.output);
    // One line at the load, naming the area and why it steps nothing (water_live::k_mixed_kept_baked).
    CHECK_MESSAGE(count_of(kept.output, "engine-view: live water \"brook\" is a mixed area: ") == 1u,
                  kept.output);
    // The sentence is in the summary's `baked_because` too (the runner merges stdout and stderr), so
    // the line is counted by its own prefix.
    CHECK(count_of(kept.output,
                   "is a mixed area: it keeps its channels' reaches baked, and steps nothing") == 1u);
    JsonValue summary;
    REQUIRE_MESSAGE(summary_of(kept, summary), kept.output);
    const JsonValue* block = summary.find("live_water");
    REQUIRE_MESSAGE((block != nullptr && block->is_object()), kept.output);
    const JsonValue* tier = block->find("tier");
    REQUIRE(tier != nullptr);
    CHECK(std::string(tier->as_string()) == "mixed");
    const JsonValue* because = block->find("baked_because");
    REQUIRE(because != nullptr);
    CHECK(std::string(because->as_string()).find("ADR-0083 decision 6") != std::string::npos);
    // Named water is refused at the load, by the shape check's sentence.
    CHECK(refused.exit_code == 1);
    CHECK_MESSAGE(refused.output.find("names water of its own") != std::string::npos,
                  refused.output);
  }
}
