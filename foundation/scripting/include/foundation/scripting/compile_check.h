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
#include <core/platform/crash.h>  // ENGINE_FAULT_UNDER_SANITIZER

#include <string>
#include <string_view>

namespace engine::scripting {

// How deep a script may nest, in the levels Luau's parser counts: the block a statement stands in
// is one, the expression in it another, and each parenthesis, table, call or block inside that one
// more; a chain of operators, calls or `elseif`s counts a level a link. Past it a source does not
// compile, and the error names this number.
//
// Luau's own limit is 1000. Its parser and its compiler recurse over the nesting, and a source is
// any client's text, so the depth has to fit the smallest stack one is compiled on: the megabyte
// MSVC's linker gives a thread.
//
// The rule: the deepest script uses at most half of that stack in `msvc-debug`, the build with the
// largest frames that is not an instrument, with room to spare for a compiler whose frames nobody
// has measured. The other half is for the frames above the compile. tests/nesting_stack_tests.cpp
// measures it and fails where it does not hold; the answer to that is a smaller number here, not a
// larger stack, which a linker option gives one executable's threads on one platform. Measured
// 2026-12-23: 256 levels do not hold the rule and half the stack holds 200. 192 holds it by a page
// or two in that one build, which is no margin, so 128, about a third of the stack. The page has
// the figures.
//
// A sanitizer's build is an instrument: its frames are larger for what it adds to them, so its
// limit is smaller, by the same rule on its own frames, and says nothing of what ships. 64 is an
// estimate, not measured yet.
//
// It holds for the whole process, because Luau keeps its limit in one variable: `ScriptContext::
// load`, `run_program` (engine-host's console) and `check_compiles` refuse the same source.
#if ENGINE_FAULT_UNDER_SANITIZER
inline constexpr i32 k_max_script_nesting = 64;
#else
inline constexpr i32 k_max_script_nesting = 128;
#endif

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
