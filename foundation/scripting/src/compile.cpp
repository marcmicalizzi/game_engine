// Luau source to bytecode, or to the line and the words of its first error (compile.h), and the
// check that stops there (compile_check.h).

#include "compile.h"

#include <foundation/scripting/compile_check.h>

#include <luacode.h>
#include <utility>

namespace engine::scripting {

CompiledSource compile_source(std::string_view source) {
  lua_CompileOptions options{};
  options.optimizationLevel = 1;  // no inlining: line numbers in errors stay the source's
  options.debugLevel = 1;         // line info and function names, for errors
  CompiledSource out;
  size_t size = 0;
  out.bytecode.reset(luau_compile(source.data(), source.size(), &options, &size));
  if (out.bytecode == nullptr) {
    out.message = "the compiler produced nothing";
    return out;
  }
  if (size != 0 && out.bytecode.get()[0] != 0) {
    out.size = size;
    return out;
  }
  // An encoded compile error: a zero byte, then ":<line>: <message>".
  std::string_view text =
      size > 1 ? std::string_view(out.bytecode.get() + 1, size - 1) : std::string_view();
  if (!text.empty() && text[0] == ':') {
    usize i = 1;
    while (i < text.size() && text[i] >= '0' && text[i] <= '9') {
      out.line = out.line * 10 + static_cast<u32>(text[i] - '0');
      ++i;
    }
    if (i + 1 < text.size() && text[i] == ':' && text[i + 1] == ' ') text = text.substr(i + 2);
  }
  out.message.assign(text);
  out.bytecode.reset();  // after the copy: `text` looks into it
  return out;
}

CompileCheck check_compiles(std::string_view source) {
  CompiledSource compiled = compile_source(source);
  CompileCheck out;
  out.ok = compiled.bytecode != nullptr;
  out.line = compiled.line;
  out.message = std::move(compiled.message);
  return out;
}

}  // namespace engine::scripting
