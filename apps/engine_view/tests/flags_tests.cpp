// engine-view's flags as one table (flags.h; docs/subsystems/apps.md, "engine-view's flags are a
// table"; roadmap T243), walked with no GPU and no window in every configuration: each row parses
// its example and takes exactly its values, each value-taking row refuses a missing value, an
// unknown argument is refused, the usage is the synopsis, the rows' blocks in order and the exit
// codes, every flag but `--help` is named in it, and the hard rows land where they always did.
#include "../flags.h"

#include <doctest/doctest.h>

#include <cstdio>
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
  CHECK(table.size() == 152);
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
    // Every flag is named in the usage, in its own block, another row's, or the synopsis. `--help`
    // is the one the usage has never named (seen in T243, 2026-12-01; the usage's text is
    // unchanged).
    if (flag.name != "--help") CHECK(names_flag(text, flag.name));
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
