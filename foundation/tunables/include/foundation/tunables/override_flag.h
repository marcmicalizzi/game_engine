#pragma once

// The command line's `--tunable <name=value,...>`, read one way by every program that takes it
// (F65; docs/subsystems/tunables.md, "On a command line"). A program finds the flag and its value
// with its own parser, hands each value to `add_override_flag`, and applies them all once, before
// anything reads a tunable, with `apply_override_flags`: so a repeated flag, a refusal's words and
// its exit code are the same whichever program is asked.

#include <cstdio>
#include <string>
#include <string_view>

namespace engine::tunables {

// One flag's value after those before it. Repeated flags accumulate, in order, into one comma list,
// so a later value for the same name wins exactly as it does within one list.
void add_override_flag(std::string& overrides, std::string_view value);

// Applies the list (`apply_overrides`; an empty one changes nothing). False when an entry is
// malformed, names no tunable of this executable or is refused by its tunable: the first problem
// is then on `err` as "<program>: --tunable: <problem>", and the caller exits with its usage code.
bool apply_override_flags(const char* program, std::string_view overrides, std::FILE* err);

}  // namespace engine::tunables
