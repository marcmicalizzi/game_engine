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

struct CompileCheck {
  bool ok = false;
  // The first error, when `ok` is false: its 1-based line, 0 when the compiler named none, and its
  // text without the position.
  u32 line = 0;
  std::string message;
};

// Compiles `source` and throws the result away. The compiler recurses over the source's nesting,
// to a depth it bounds itself at 1000 (`LuauRecursionLimit`), past which it answers an error: a
// caller handing it text it does not trust gives its thread the stack for that depth
// (apps/engine_host/CMakeLists.txt).
CompileCheck check_compiles(std::string_view source);

}  // namespace engine::scripting
