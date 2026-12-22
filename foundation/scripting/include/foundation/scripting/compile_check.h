#pragma once

// Whether a script compiles, without running it (docs/subsystems/scripting.md, "Checking a script
// before it runs"): the check behind engine-host's `script.check` (roadmap G49).
//
// The answer is the one `ScriptContext::load` and `run_program` would give, because all three
// compile through the same function: a source this passes does not come back from either as
// `CompileError`, and one it refuses comes back with the same line and the same words. No VM is
// made, no global is read and nothing of the source is executed, so the top level of a script that
// loops forever or calls a method checks in the time it takes to compile.
//
// It checks no types: a misspelt field or a wrong argument is a program that compiles. And it
// reports one error, the first, because that is all Luau's compiler hands back.

#include <core/base/types.h>

#include <string>
#include <string_view>

namespace engine::scripting {

// How deep a script may nest, in the levels Luau's parser counts: a statement is one, the
// expression in it another, and each parenthesis, table, call or block inside it more; a chain of
// operators, calls or `elseif`s counts a level a link. Past it a source does not compile, and the
// error names this number.
//
// Luau's own limit is 1000. Its parser and its compiler recurse over the nesting, and a source is
// any client's text, so the depth has to fit the smallest stack one is compiled on: the megabyte
// MSVC's linker gives a thread. By estimate, not run, a level costs about 3 KB in an MSVC debug
// build, so 256 of them want 0.8 MB. The tight builds are that one and AddressSanitizer's, where a
// level costs more: Luau's own tests, linked with two megabytes, lower the depth to 300 and 200.
//
// It holds for the whole process, because Luau keeps its limit in one variable: `ScriptContext::
// load`, `run_program` (engine-host's console) and `check_compiles` refuse the same source.
inline constexpr i32 k_max_script_nesting = 256;

struct CompileCheck {
  bool ok = false;
  // The first error, when `ok` is false: its 1-based line, 0 when the compiler named none, and its
  // text without the position.
  u32 line = 0;
  std::string message;
};

// Compiles `source` and throws the result away. Safe to call from any thread, and beside a compile
// on another.
CompileCheck check_compiles(std::string_view source);

}  // namespace engine::scripting
