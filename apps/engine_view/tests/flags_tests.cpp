// engine-view's flags as one table (flags.h; docs/subsystems/apps.md, "engine-view's flags are a
// table"; roadmap T243), walked with no GPU and no window in every configuration: each row parses
// its example and takes exactly its values, each value-taking row refuses a missing value, an
// unknown argument is refused, the usage is the synopsis, the rows' blocks in order and the exit
// codes, every flag and alias is named in the synopsis, and the hard rows land where they always
// did. Since T265 (2026-12-02) a case each holds a row to what its usage line says: a count within
// u32, a whole number, 0 where the line allows it, a line with every refusal, ASCII throughout.
#include "../flags.h"

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <cstdio>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace engine;

namespace {

// Where a refusal's line goes while the case reads the result: the null device, so a hundred lines
// of "needs a value" do not bury the case's own output.
#if defined(_WIN32)
constexpr const char* k_null_device = "NUL";
#else
constexpr const char* k_null_device = "/dev/null";
#endif

struct Quiet {
  std::FILE* file = std::fopen(k_null_device, "w");
  ~Quiet() {
    if (file != nullptr) std::fclose(file);
  }
};

// Parses `args` (no program name) into `options`.
view::FlagResult parse(const std::vector<std::string>& args, view::Options& options,
                       std::FILE* err) {
  std::vector<const char*> argv{"engine-view"};
  for (const std::string& arg : args)
    argv.push_back(arg.c_str());
  return view::parse_flags(static_cast<int>(argv.size()), argv.data(), options, err);
}

// A row's example, split at its spaces.
std::vector<std::string> example_values(const view::Flag& flag) {
  std::vector<std::string> out;
  std::string_view rest = flag.example;
  while (!rest.empty()) {
    const size_t space = rest.find(' ');
    out.emplace_back(rest.substr(0, space));
    if (space == std::string_view::npos) break;
    rest.remove_prefix(space + 1);
  }
  return out;
}

bool flag_letter(char c) { return c == '-' || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); }

// Whether `name` stands in `text` as a whole flag, not as the start or the end of a longer one.
bool names_flag(std::string_view text, std::string_view name) {
  for (size_t at = text.find(name); at != std::string_view::npos; at = text.find(name, at + 1)) {
    const size_t end = at + name.size();
    if ((at == 0 || !flag_letter(text[at - 1])) && (end == text.size() || !flag_letter(text[end])))
      return true;
  }
  return false;
}

}  // namespace

TEST_CASE("flags: every row parses its example and takes exactly its values") {
  const Quiet quiet;
  REQUIRE(quiet.file != nullptr);
  const std::span<const view::Flag> table = view::flag_table();
  CHECK(table.size() == 154);
  for (const view::Flag& flag : table) {
    CAPTURE(flag.name);
    REQUIRE(flag.land != nullptr);
    const std::vector<std::string> values = example_values(flag);
    CHECK(values.size() == view::values_taken(flag.takes));
    std::vector<std::string> args{std::string(flag.name)};
    args.insert(args.end(), values.begin(), values.end());
    view::Options options;
    const view::FlagResult want = flag.name == "--help"      ? view::FlagResult::help
                                  : flag.name == "--version" ? view::FlagResult::version
                                                             : view::FlagResult::run;
    // A row that took one value too few would read the next as a flag, one too many would find it
    // missing: either is `usage`, so `run` says the count is right. The same again followed by a
    // flag that takes nothing shows the parse goes on past the row.
    CHECK(parse(args, options, quiet.file) == want);
    // land_text's last arm is --dump-action-map, which run_view obeys by writing a map and exiting
    // 0: a text row its list left out would fall through to it, so no other row may land there.
    if (flag.name == "--dump-action-map")
      CHECK(options.dump_action_map == flag.example);
    else
      CHECK(options.dump_action_map.empty());
    if (want == view::FlagResult::run) {
      args.emplace_back("--offscreen");
      view::Options after;
      CHECK(parse(args, after, quiet.file) == view::FlagResult::run);
      CHECK(after.offscreen);
    }
    if (flag.takes == view::FlagTakes::optional_value) {
      view::Options bare;
      CHECK(parse({std::string(flag.name), "--offscreen"}, bare, quiet.file) ==
            view::FlagResult::run);
      CHECK(bare.offscreen);
    }
    if (!flag.alias.empty()) {
      view::Options aliased;
      CHECK(parse({std::string(flag.alias)}, aliased, quiet.file) == want);
    }
  }
}

TEST_CASE(
    "flags: a row that takes values refuses a missing one, and an unknown argument is refused") {
  const Quiet quiet;
  REQUIRE(quiet.file != nullptr);
  for (const view::Flag& flag : view::flag_table()) {
    CAPTURE(flag.name);
    if (flag.takes == view::FlagTakes::nothing || flag.takes == view::FlagTakes::optional_value)
      continue;
    // Every value but the last: the parse runs out on the last one.
    std::vector<std::string> args{std::string(flag.name)};
    const std::vector<std::string> values = example_values(flag);
    args.insert(args.end(), values.begin(), values.end() - 1);
    view::Options options;
    CHECK(parse(args, options, quiet.file) == view::FlagResult::usage);
  }
  view::Options options;
  CHECK(parse({"--no-such-flag"}, options, quiet.file) == view::FlagResult::usage);
  CHECK(parse({"scene.json"}, options, quiet.file) == view::FlagResult::usage);
  CHECK(parse({""}, options, quiet.file) == view::FlagResult::usage);
  CHECK(parse({"--width", "640", "--no-such-flag", "--help"}, options, quiet.file) ==
        view::FlagResult::usage);
  CHECK(view::find_flag("--no-such-flag") == nullptr);
}

TEST_CASE(
    "flags: the usage is the synopsis, every row's block in table order, and the exit codes") {
  std::string usage;
  view::write_usage([](std::string_view text,
                       void* context) { static_cast<std::string*>(context)->append(text); },
                    &usage);
  const std::string_view text = usage;
  const std::string_view synopsis = view::usage_synopsis();
  const std::string_view footer = view::usage_footer();
  REQUIRE(text.substr(0, synopsis.size()) == synopsis);
  REQUIRE(text.substr(text.size() - footer.size()) == footer);
  std::string_view descriptions =
      text.substr(synopsis.size(), text.size() - synopsis.size() - footer.size());

  const std::span<const view::Flag> table = view::flag_table();
  for (size_t r = 0; r < table.size(); ++r) {
    const view::Flag& flag = table[r];
    CAPTURE(flag.name);
    // Names and aliases are unique.
    CHECK(view::find_flag(flag.name) == &flag);
    for (size_t other = r + 1; other < table.size(); ++other) {
      CHECK(table[other].name != flag.name);
      if (!flag.alias.empty()) CHECK(table[other].name != flag.alias);
    }
    // Every flag and alias is named in the synopsis, `--help` and `-h` included (T265: until
    // 2026-12-02 the usage never named them and the synopsis left out 37 rows).
    CHECK(names_flag(synopsis, flag.name));
    if (!flag.alias.empty()) CHECK(names_flag(synopsis, flag.alias));
    if (flag.help.empty()) continue;
    // A block is the row's own: it opens with the row's name, ends a line, and names no other flag
    // at the start of a line; the descriptions are the blocks in table order.
    const std::string opening = "  " + std::string(flag.name);
    CHECK(flag.help.substr(0, opening.size()) == opening);
    CHECK(flag.help.back() == '\n');
    CHECK(flag.help.find("\n  --") == std::string_view::npos);
    REQUIRE(descriptions.substr(0, flag.help.size()) == flag.help);
    descriptions.remove_prefix(flag.help.size());
  }
  CHECK(descriptions.empty());
}

TEST_CASE("flags: the usage is ASCII, so every console's code page prints it as written") {
  // T265: the section signs and dashes were UTF-8, and a cp437 console printed each as two
  // other characters.
  std::string usage;
  view::write_usage([](std::string_view text,
                       void* context) { static_cast<std::string*>(context)->append(text); },
                    &usage);
  usize outside = 0;
  for (const char c : usage)
    outside += static_cast<unsigned char>(c) >= 0x80 ? 1 : 0;
  CHECK(outside == 0);
}

TEST_CASE("flags: a count is decimal digits within u32 on every platform") {
  const Quiet quiet;
  REQUIRE(quiet.file != nullptr);
  view::Options o;
  REQUIRE(parse({"--frames", "4294967295"}, o, quiet.file) == view::FlagResult::run);
  CHECK(o.frames == 4294967295u);
  // T265: strtoul saturated 4294967296 to 4294967295 where unsigned long is 32 bits, and read
  // "-1" as that same number; a sign or a space before the digits was taken too.
  const char* const counts[] = {
      "--width",         "--height",  "--frames",         "--capture-every",    "--temporal-from",
      "--adapter",       "--grid",    "--grid-instances", "--deform-pool-mib",  "--rt-budget-mib",
      "--reference",     "--bounces", "--spp-batch",      "--static-shape-kib", "--page-budget",
      "--upload-budget", "--warmup",  "--wait-quiet"};
  for (const char* const flag : counts) {
    CAPTURE(std::string(flag));
    for (const char* const bad :
         {"4294967296", "18446744073709551616", "-1", "+5", " 5", "5 ", "0x10", "5.0"}) {
      CAPTURE(std::string(bad));
      view::Options refused;
      CHECK(parse({flag, bad}, refused, quiet.file) == view::FlagResult::usage);
    }
  }
  // Two counts land multiplied by 1024 in a u32: past 4194303 they wrapped to a small budget. They
  // take the protocol's bounds, which their lines state: 65536 MiB and 1048576 KiB.
  view::Options budgets;
  REQUIRE(parse({"--deform-pool-mib", "65536", "--upload-budget", "1048576"}, budgets,
                quiet.file) == view::FlagResult::run);
  CHECK(budgets.settings.deform_pool_kib == 65536u * 1024u);
  CHECK(budgets.settings.upload_budget_bytes == 1048576u * 1024u);
  view::Options over;
  CHECK(parse({"--deform-pool-mib", "65537"}, over, quiet.file) == view::FlagResult::usage);
  CHECK(parse({"--upload-budget", "1048577"}, over, quiet.file) == view::FlagResult::usage);
  CHECK(parse({"--deform-pool-mib", "4194304"}, over, quiet.file) == view::FlagResult::usage);
  CHECK(parse({"--upload-budget", "4194304"}, over, quiet.file) == view::FlagResult::usage);
}

TEST_CASE("flags: --collision-draw-radius takes metres above 0, the whole value a number") {
  const Quiet quiet;
  REQUIRE(quiet.file != nullptr);
  view::Options o;
  REQUIRE(parse({"--collision-draw-radius", "12.5"}, o, quiet.file) == view::FlagResult::run);
  CHECK(o.collision_draw);
  CHECK(o.collision_draw_radius == 12.5f);
  REQUIRE(parse({"--collision-draw-radius", "1000000"}, o, quiet.file) == view::FlagResult::run);
  CHECK(o.collision_draw_radius == 1000000.0f);
  // T265: strtof alone took "5abc" as 5. The line says above 0 and at most 1000000.
  for (const char* const bad : {"5abc", "0", "-1", "abc", "", "inf", "nan", "1000001"}) {
    CAPTURE(std::string(bad));
    view::Options refused;
    CHECK(parse({"--collision-draw-radius", bad}, refused, quiet.file) == view::FlagResult::usage);
  }
}

TEST_CASE("flags: --memory-report-floor-mib refuses 0 or a non-number with a line") {
  const test::TempDir tmp("engine_view_flags_floor");
  REQUIRE(tmp.ok());
  for (const char* const bad : {"0", "x", "-1"}) {
    CAPTURE(std::string(bad));
    const std::string path = tmp.file(std::string("err-") + (bad[0] == '-' ? "neg" : bad));
    std::FILE* err = nullptr;
#if defined(_MSC_VER)
    if (fopen_s(&err, path.c_str(), "w+b") != 0) err = nullptr;
#else
    err = std::fopen(path.c_str(), "w+b");
#endif
    REQUIRE(err != nullptr);
    view::Options o;
    const view::FlagResult result = parse({"--memory-report-floor-mib", bad}, o, err);
    // T265: the refusal printed nothing, so the run ended with exit 2 and no word of why.
    std::fflush(err);
    std::rewind(err);
    std::string said;
    for (int c = std::fgetc(err); c != EOF; c = std::fgetc(err))
      said.push_back(static_cast<char>(c));
    std::fclose(err);
    CHECK(result == view::FlagResult::usage);
    CHECK(said == "engine-view: --memory-report-floor-mib expects MiB, 1 or more\n");
    CHECK(o.memory_report_floor_mib == 0);
  }
  const Quiet quiet;
  REQUIRE(quiet.file != nullptr);
  view::Options o;
  REQUIRE(parse({"--memory-report-floor-mib", "1"}, o, quiet.file) == view::FlagResult::run);
  CHECK(o.memory_report_floor_mib == 1);
}

TEST_CASE("flags: --shadow-ray-distance and --shadow-ray-band take 0 or more, as they say") {
  const Quiet quiet;
  REQUIRE(quiet.file != nullptr);
  // T265: both said "0 or more" and refused 0. A distance of 0 is the maps alone and a band of 0
  // a hard switch, which the protocol's shadow_ray_distance_m and shadow_ray_band_m take too.
  view::Options o;
  REQUIRE(parse({"--shadow-ray-distance", "0", "--shadow-ray-band", "0"}, o, quiet.file) ==
          view::FlagResult::run);
  CHECK(o.settings.shadow_ray_distance_m == 0.0f);
  CHECK(o.settings.shadow_ray_band_m == 0.0f);
  REQUIRE(parse({"--shadow-ray-distance", "40", "--shadow-ray-band", "5"}, o, quiet.file) ==
          view::FlagResult::run);
  CHECK(o.settings.shadow_ray_distance_m == 40.0f);
  CHECK(o.settings.shadow_ray_band_m == 5.0f);
  for (const char* const flag : {"--shadow-ray-distance", "--shadow-ray-band"}) {
    for (const char* const bad : {"-1", "abc", "nan", "2e6"}) {
      CAPTURE(std::string(flag));
      CAPTURE(std::string(bad));
      view::Options refused;
      CHECK(parse({flag, bad}, refused, quiet.file) == view::FlagResult::usage);
    }
  }
}

TEST_CASE("flags: an optional value is not a flag, an alias included") {
  const Quiet quiet;
  REQUIRE(quiet.file != nullptr);
  // T265: `--animate -h` played a clip named "-h" where it reads as asking for the help.
  for (const char* const flag : {"--animate", "--morph-animate"}) {
    CAPTURE(std::string(flag));
    view::Options o;
    CHECK(parse({flag, "-h"}, o, quiet.file) == view::FlagResult::help);
    CHECK(o.clip.empty());
    CHECK(o.morph_clip.empty());
  }
  view::Options o;  // anything else is the clip, a name or an index
  REQUIRE(parse({"--animate", "Run", "--morph-animate", "2"}, o, quiet.file) ==
          view::FlagResult::run);
  CHECK(o.clip == "Run");
  CHECK(o.morph_clip == "2");
}

TEST_CASE(
    "flags: the rows that share a land function, repeat, imply or take several land as before") {
  const Quiet quiet;
  REQUIRE(quiet.file != nullptr);
  {
    view::Options o;  // --no-lights is both halves; each half alone keeps the other
    REQUIRE(parse({"--no-lights"}, o, quiet.file) == view::FlagResult::run);
    CHECK(!o.settings.lights);
    CHECK(!o.settings.scene_lights);
    view::Options stand_in;
    REQUIRE(parse({"--no-stand-in-lights"}, stand_in, quiet.file) == view::FlagResult::run);
    CHECK(!stand_in.settings.lights);
    CHECK(stand_in.settings.scene_lights);
    view::Options scene;
    REQUIRE(parse({"--no-scene-lights"}, scene, quiet.file) == view::FlagResult::run);
    CHECK(scene.settings.lights);
    CHECK(!scene.settings.scene_lights);
  }
  {
    view::Options o;  // repeatable: --morph adds a request, --tunable a list entry
    REQUIRE(parse({"--morph", "a=1", "--morph", "b=0.5", "--tunable", "x=1", "--tunable", "y=2"}, o,
                  quiet.file) == view::FlagResult::run);
    REQUIRE(o.morph_requests.size() == 2);
    CHECK(o.morph_requests[0] == "a=1");
    CHECK(o.morph_requests[1] == "b=0.5");
    CHECK(o.tunable_overrides == "x=1,y=2");
  }
  {
    view::Options o;  // an optional value: a following flag is not the clip
    REQUIRE(parse({"--animate", "--frames", "6", "--morph-animate", "Talk"}, o, quiet.file) ==
            view::FlagResult::run);
    CHECK(o.animate);
    CHECK(o.clip.empty());
    CHECK(o.frames == 6);
    CHECK(o.morph_animate);
    CHECK(o.morph_clip == "Talk");
  }
  {
    view::Options o;  // two and three values
    REQUIRE(parse({"--start", "1,2,3", "90,-5", "--fly", "2", "8", "30"}, o, quiet.file) ==
            view::FlagResult::run);
    CHECK(o.start_given);
    CHECK(o.start_position.x == 1.0);
    CHECK(o.start_position.z == 3.0);
    CHECK(o.start_yaw_deg == 90.0f);
    CHECK(o.start_pitch_deg == -5.0f);
    CHECK(o.fly_from == 2.0f);
    CHECK(o.fly_to == 8.0f);
    CHECK(o.fly_frames == 30);
  }
  {
    view::Options o;  // what a flag implies beside its own field
    REQUIRE(parse({"--grid", "65", "--page-budget", "64", "--census-pixels", "--game", "g.dll",
                   "--collision-draw-radius", "5"},
                  o, quiet.file) == view::FlagResult::run);
    CHECK(o.grid == 65);
    CHECK(o.procedural_given);
    CHECK(o.settings.stream);
    CHECK(o.settings.page_budget_bytes == u64{64} << 20);
    CHECK(o.census);
    CHECK(o.census_pixels);
    CHECK(o.interactive);
    CHECK(o.game == "g.dll");
    CHECK(o.collision_draw);
  }
  {
    view::Options o;  // what run_view applies after the parse, and the units a flag converts
    REQUIRE(parse({"--report", "r.json", "--memory-report-floor-mib", "16", "--deform-pool-mib",
                   "4", "--uv-weight", "500"},
                  o, quiet.file) == view::FlagResult::run);
    CHECK(o.report_given);
    CHECK(o.report == "r.json");
    CHECK(o.memory_report_floor_mib == 16);
    CHECK(o.settings.deform_pool_kib == 4096);
    CHECK(o.lod.uv_weight == 0.5f);
  }
  {
    view::Options o;  // refusals the chain made: a value its check refuses, `auto` for --shadows
    CHECK(parse({"--shadows", "auto"}, o, quiet.file) == view::FlagResult::usage);
    CHECK(parse({"--test-slow-load"}, o, quiet.file) == view::FlagResult::usage);
    CHECK(parse({"--memory-report-floor-mib", "0"}, o, quiet.file) == view::FlagResult::usage);
    CHECK(parse({"--start", "2e11,0,0", "0,0"}, o, quiet.file) == view::FlagResult::usage);
    CHECK(!o.start_given);
  }
}
