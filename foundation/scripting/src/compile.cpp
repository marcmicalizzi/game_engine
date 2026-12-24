// Luau source to bytecode, or to the line and the words of its first error (compile.h), and the
// check that stops there (compile_check.h).

#include "compile.h"

#include <foundation/scripting/compile_check.h>

#include <Luau/Common.h>
#include <luacode.h>
#include <string>
#include <utility>

// Luau's parser's own nesting limit, a plain int it reads at every level (Ast/src/Parser.cpp,
// `Parser::incrementRecursionCounter`).
LUAU_FASTINT(LuauRecursionLimit)

namespace engine::scripting {

namespace {

// How that function words its refusal. Luau gives a parse error a line and a text and no code, so
// the text is the only way to tell this refusal from another. compile_check_tests.cpp holds the
// whole message, so a Luau that words it differently fails there.
constexpr std::string_view k_nesting_refusal = "Exceeded allowed recursion depth";

// Puts `k_max_script_nesting` in the place of Luau's 1000, once a process. Every compile comes
// through here before it parses, and a function's static is initialized by one thread while any
// other that arrives waits for it, so the one write comes before every read and no two threads'
// compiles race on it. Not a namespace-scope initializer: Luau's variable has one of its own, in
// another file, and which ran last would decide the limit.
void limit_nesting() {
  [[maybe_unused]] static const bool limited = [] {
    FInt::LuauRecursionLimit.value = k_max_script_nesting;
    return true;
  }();
}

}  // namespace

CompiledSource compile_source(std::string_view source) {
  limit_nesting();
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
  // Luau's words say neither what the depth allowed is nor that a flat chain has one, which is how
  // a script that nests nothing meets it.
  if (text.starts_with(k_nesting_refusal)) {
    out.message += " (a script may nest " + std::to_string(k_max_script_nesting) +
                   " levels, and each link of a chain of operators, calls or elseifs is one: write "
                   "a long chain as a table and a loop, or table.concat)";
  }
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
