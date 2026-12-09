#pragma once

#include <core/log/log.h>

#include <string>
#include <string_view>

namespace engine::log {

// How a host reads its `--log <spec>` (roadmap T322; docs/subsystems/log.md, "A host's --log").
// A category is heard only at or above both its own level and the global floor (Category::enabled),
// so `apply_level_spec("warn")` followed by `apply_level_spec("renderer=info")` raises the
// renderer's own level and leaves the floor at warn, and not one of its info lines is printed. A
// host means the other thing: every category the spec names at the level it names, every other one
// at the spec's bare level (or `unnamed`, what the host shows by default, when the spec has none),
// and the floor no higher than the lowest of them. So this function holds the unnamed categories at
// their level by a `*=<level>` entry (remembered for categories registered later, as every entry
// is), applies the spec over it, and then lowers the floor. Header-only on purpose: it is the
// hosts' reading, and `core/log`'s own rule (a floor on top of every category) does not change.
// Returns false and changes nothing when an entry is malformed; the error names it as
// apply_level_spec's does.
inline bool apply_host_level_spec(std::string_view spec, Level unnamed,
                                  std::string* error = nullptr) {
  const auto trim = [](std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t'))
      s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t'))
      s.remove_suffix(1);
    return s;
  };
  Level bare = unnamed;
  Level lowest_named = Level::Off;
  std::string_view rest = spec;
  while (!rest.empty()) {
    const usize comma = rest.find(',');
    const std::string_view entry = trim(rest.substr(0, comma));
    rest = comma == std::string_view::npos ? std::string_view{} : rest.substr(comma + 1);
    if (entry.empty()) continue;
    const usize eq = entry.find('=');
    const bool named = eq != std::string_view::npos;
    Level level = Level::Off;
    const bool ok =
        named ? !trim(entry.substr(0, eq)).empty() && parse_level(trim(entry.substr(eq + 1)), level)
              : parse_level(entry, level);
    if (!ok) {
      if (error != nullptr) {
        error->assign("malformed log level entry '");
        error->append(entry);
        error->append("'; expected 'level' or 'category=level'");
      }
      return false;
    }
    if (!named)
      bare = level;
    else if (level < lowest_named)
      lowest_named = level;
  }
  std::string unnamed_entry = "*=";
  unnamed_entry.append(level_name(bare));
  if (!apply_level_spec(unnamed_entry, error) || !apply_level_spec(spec, error)) return false;
  set_global_min_level(lowest_named < bare ? lowest_named : bare);
  return true;
}

}  // namespace engine::log
