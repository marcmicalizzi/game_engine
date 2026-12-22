#include "scene_water.h"

#include <domain/scene_gen/open_reach.h>
#include <foundation/tunables/tunables.h>

#include <cstdio>
#include <string>

namespace engine::content {

namespace {

constexpr std::string_view k_flag = "--tunable";
constexpr std::string_view k_taken = "water.open_reach";

std::string_view trimmed(std::string_view text) noexcept {
  while (!text.empty() && text.front() == ' ')
    text.remove_prefix(1);
  while (!text.empty() && text.back() == ' ')
    text.remove_suffix(1);
  return text;
}

int length_of(std::string_view text) noexcept { return static_cast<int>(text.size()); }

// Every name of the list is asked before any value is set.
bool names_taken(std::string_view command, std::string_view spec) {
  bool any = false;
  std::string_view rest = spec;
  while (!rest.empty()) {
    const usize comma = rest.find(',');
    const std::string_view entry = trimmed(rest.substr(0, comma));
    rest = comma == std::string_view::npos ? std::string_view{} : rest.substr(comma + 1);
    if (entry.empty()) continue;
    any = true;
    const std::string_view name = trimmed(entry.substr(0, entry.find('=')));
    if (name == k_taken) continue;
    std::fprintf(stderr,
                 "engine-content %.*s: --tunable takes %.*s alone, not '%.*s': what this command "
                 "writes is found by a key that names no other tunable\n",
                 length_of(command), command.data(), length_of(k_taken), k_taken.data(),
                 length_of(name), name.data());
    return false;
  }
  if (!any)
    std::fprintf(stderr, "engine-content %.*s: --tunable wants %.*s=true or =false\n",
                 length_of(command), command.data(), length_of(k_taken), k_taken.data());
  return any;
}

}  // namespace

bool reads_scene_water(std::string_view command) noexcept {
  constexpr std::string_view k_commands[] = {"channels", "falls",  "flow",
                                             "routes",   "village", "masks",
                                             "ground",   "facts",  "terrain-masks"};
  for (const std::string_view name : k_commands)
    if (command == name) return true;
  return false;
}

bool take_tunables(int& argc, char** argv) {
  if (argc < 3) return true;
  const std::string_view command = argv[1];
  int kept = 2;
  for (int i = 2; i < argc; ++i) {
    if (std::string_view(argv[i]) != k_flag) {
      argv[kept++] = argv[i];
      continue;
    }
    if (!reads_scene_water(command)) {
      std::fprintf(stderr,
                   "engine-content %.*s: --tunable is for a command that reads a scene's water\n",
                   length_of(command), command.data());
      return false;
    }
    if (i + 1 >= argc) {
      std::fprintf(stderr, "engine-content %.*s: --tunable needs a value\n", length_of(command),
                   command.data());
      return false;
    }
    const std::string_view spec = argv[++i];
    if (!names_taken(command, spec)) return false;
    std::string error;
    if (!tunables::apply_overrides(spec, &error)) {
      std::fprintf(stderr, "engine-content %.*s: --tunable: %s\n", length_of(command),
                   command.data(), error.c_str());
      return false;
    }
  }
  if (kept < argc) argv[kept] = nullptr;
  argc = kept;
  return true;
}

void hold_scene_water(const char* command, std::span<const scene::WaterBody> bodies, f64 extent_m,
                      const scene_gen::Ground& ground, jobs::JobSystem* jobs,
                      scene_gen::Exclusion& exclusion) {
  scene_gen::OpenReachReport report;
  if (!scene_gen::hold_open_water(bodies, extent_m, ground, jobs, exclusion, &report)) {
    if (report.left != nullptr)
      std::fprintf(stderr,
                   "engine-content %s: water.open_reach: planned as without it, because %s\n",
                   command, report.left);
    return;
  }
  const f64 spacing = static_cast<f64>(report.spacing_mm) / 1000.0;
  if (report.dry_nodes == 0) {
    std::fprintf(stderr,
                 "engine-content %s: water.open_reach: the open water gets to every place below "
                 "its level (asked every %.2f m)\n",
                 command, spacing);
    return;
  }
  std::fprintf(stderr,
               "engine-content %s: water.open_reach: places below its level the open water cannot "
               "get to: %u, %.0f m2, planned as dry (asked every %.2f m)\n",
               command, report.basins, static_cast<f64>(report.dry_nodes) * spacing * spacing,
               spacing);
}

}  // namespace engine::content
