#pragma once

// The one place the module calls Luau's compiler: loading a script, running a program and checking
// one without running it (compile_check.h) all compile here, so they cannot disagree about which
// options a source is compiled with or what its error says.

#include <core/base/types.h>

#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>

namespace engine::scripting {

// luau_compile's buffer is malloc's, and is the caller's to free (luacode.h).
struct FreeBytecode {
  void operator()(char* bytes) const noexcept { std::free(bytes); }
};

struct CompiledSource {
  // Null when the source did not compile; `line` (1-based, 0 for none) and `message` say why.
  std::unique_ptr<char, FreeBytecode> bytecode;
  usize size = 0;
  u32 line = 0;
  std::string message;
};

CompiledSource compile_source(std::string_view source);

}  // namespace engine::scripting
