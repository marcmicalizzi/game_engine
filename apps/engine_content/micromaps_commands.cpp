// engine-content micromaps prune: the micromap packs a merge left behind, removed by hand (roadmap
// R432; docs/subsystems/apps.md, "engine-content micromaps prune"; renderer.md, "Superseded packs
// are removed by hand").
//
//   micromaps prune --ddc <dir> [--dry-run]
//
// A load that merges a generation's packs (R211) removes none of them, because it cannot know that
// another program is not about to open one. Whoever runs this knows that nothing is loading. It
// removes what the store itself marks superseded and nothing else
// (`renderer::remove_superseded_micromaps`), after reading whole each pack that holds those parts.
// `--ddc` has no default: this deletes, and an installed binary has no repository above it to find
// a root from, so the root is always one somebody named.
//
// One JSON line: `removed` the packs removed and `bytes_freed` their bytes (with `--dry-run`, which
// removes nothing, the packs that would be), `left` every pack left for a reason of its own with
// why, `kept` how many others there are, none superseded, `generations` the folders looked in, and
// `error` when the root was refused and nothing was looked at.
// Exit 0; 1 for a root that is no directory, a store that is a link, or a superseded pack the
// system would not remove (the line is printed all the same, and says which); 2 for usage.
#include "content_commands.h"

#include <core/json/json.h>
#include <core/json/json_value.h>
#include <systems/renderer/micromap_cache.h>

#include <cstdio>
#include <string>
#include <string_view>
#include <utility>

namespace engine::content {

namespace {

constexpr int k_exit_ok = 0;
constexpr int k_exit_failed = 1;
constexpr int k_exit_usage = 2;

const char* k_usage =
    "usage: engine-content micromaps prune --ddc <dir> [--dry-run]\n"
    "  removes the packs of <dir>/micromaps whose every part a later merge wrote into another;\n"
    "  run it while nothing loads from <dir>. --dry-run prints them and removes nothing\n";

int usage(const char* why) {
  std::fprintf(stderr, "engine-content micromaps: %s\n%s", why, k_usage);
  return k_exit_usage;
}

JsonValue notes_json(const Vector<renderer::MicromapPackNote>& notes) {
  JsonValue out = JsonValue::array();
  for (const renderer::MicromapPackNote& note : notes) {
    JsonValue one = JsonValue::object();
    one.set("bytes", JsonValue(note.bytes));
    one.set("pack", JsonValue(note.pack));
    if (!note.why.empty()) one.set("why", JsonValue(note.why));
    out.push_back(std::move(one));
  }
  return out;
}

}  // namespace

int micromaps_command(int argc, char** argv) {
  // argv[1] is "micromaps", argv[2] the subcommand.
  if (argc < 3 || std::string_view(argv[2]) != "prune") return usage("the subcommand is prune");
  std::string ddc;
  bool dry_run = false;
  for (int i = 3; i < argc; ++i) {
    const std::string_view arg = argv[i];
    if (arg == "--ddc" && i + 1 < argc) {
      ddc = argv[++i];
    } else if (arg == "--dry-run") {
      dry_run = true;
    } else {
      return usage("unknown argument");
    }
  }
  if (ddc.empty()) return usage("name the derived-data root with --ddc <dir>");
  renderer::MicromapSupersededReport report;
  std::string error;
  const bool looked = renderer::remove_superseded_micromaps(ddc, dry_run, report, &error);
  if (!looked) std::fprintf(stderr, "engine-content micromaps prune: %s\n", error.c_str());
  JsonValue line = JsonValue::object();
  line.set("bytes_freed", JsonValue(report.bytes));
  line.set("dry_run", JsonValue(dry_run));
  if (!looked) line.set("error", JsonValue(error));
  line.set("generations", JsonValue(report.generations));
  line.set("kept", JsonValue(report.kept));
  line.set("left", notes_json(report.left));
  line.set("removed", notes_json(report.removed));
  JsonWriteOptions compact;
  compact.pretty = false;
  std::printf("%s\n", write_json(line, compact).c_str());
  return looked && report.failed == 0 ? k_exit_ok : k_exit_failed;
}

}  // namespace engine::content
