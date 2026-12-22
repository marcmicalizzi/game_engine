// What engine-host's `script.check` and `script.types` stand on (roadmap G49; docs/subsystems/
// scripting.md, "Checking a script before it runs"): the compile-only check answers what loading
// the same source would and runs none of it, a source nested to the limit compiles and one past it
// is refused with the limit named, and the definition file of every schema type the engine
// declares — not only the test schema's — loads into the analyser.
#include "luau_check.h"

#include <core/schema/type_info.h>
#include <foundation/scripting/compile_check.h>
#include <foundation/scripting/script_context.h>
#include <foundation/scripting/type_definitions.h>

#include <doctest/doctest.h>

#include <string>
#include <string_view>

using namespace engine;
using scripting::check_compiles;
using scripting::CompileCheck;
using scripting::ScriptContext;
using scripting::ScriptId;
using scripting::Status;
using scripting::test::check_luau;
using scripting::test::CheckResult;
using scripting::test::describe;

namespace {

// More locals in one function than Luau has registers for: it parses, and the compiler refuses it,
// which is the second of the two ways a source fails to compile. Each is a call's result, because
// the compiler gives a local that holds a constant no register.
std::string too_many_locals() {
  std::string out;
  for (u32 i = 0; i < 300; ++i)
    out += "local v" + std::to_string(i) + " = f()\n";
  return out;
}

// A source `levels` deep as Luau's parser counts (compile_check.h), on its second line: the
// statement is one, its expression another, and each parenthesis one more.
std::string parentheses(i32 levels) {
  const usize count = static_cast<usize>(levels - 2);
  return "local a = 1\nlocal v = " + std::string(count, '(') + "a" + std::string(count, ')') +
         "\nreturn v\n";
}

// The same depth with nothing inside anything: each operator of a chain is a level too.
std::string sum(i32 levels) {
  std::string out = "local a = 1\nlocal v = a";
  for (i32 i = 2; i < levels; ++i)
    out += " + a";
  return out + "\nreturn v\n";
}

struct Source {
  std::string label;
  std::string text;
  bool compiles;
};

}  // namespace

TEST_CASE("scripting compile check: it answers what loading the same source answers") {
  const Source sources[] = {
      {"empty", "", true},
      {"a program", "local n = 0\nfor i = 1, 3 do n += i end\nreturn n\n", true},
      {"a wrong type, which is not looked at", "--!strict\nlocal n: number = \"text\"\n", true},
      {"a syntax error", "local a = 1\nlocal b = = 2\n", false},
      {"an unfinished function", "function f()\n  return 1\n", false},
      {"a stray byte", "local a = 1\n\x01\n", false},
      {"more locals than registers", too_many_locals(), false},
  };
  for (const Source& source : sources) {
    INFO(source.label);
    const CompileCheck check = check_compiles(source.text);
    INFO(check.message);
    CHECK(check.ok == source.compiles);

    ScriptContext context;
    ScriptId id;
    const Status loaded = context.load("source.luau", source.text, id);
    const bool load_compiled = loaded != Status::CompileError;
    CHECK(check.ok == load_compiled);
    if (check.ok) {
      CHECK(check.line == 0u);
      CHECK(check.message.empty());
    } else {
      CHECK(check.line > 0u);
      CHECK_FALSE(check.message.empty());
      CHECK(check.line == context.last_error().line);
      CHECK(check.message == context.last_error().message);
    }
  }

  // The line is the source's own, 1-based, and the text carries no position of its own.
  const CompileCheck second_line = check_compiles("local a = 1\nlocal b = = 2\n");
  CHECK(second_line.line == 2u);
  CHECK(second_line.message.find(":2:") == std::string::npos);
}

TEST_CASE("scripting compile check: a script nests to the limit, and past it is told the limit") {
  using scripting::k_max_script_nesting;
  // The whole text, Luau's half included: compile.cpp knows this refusal by its words, and a Luau
  // that changes them has to be noticed here.
  const std::string refusal =
      "Exceeded allowed recursion depth; simplify your expression to make the code compile "
      "(a script may nest " +
      std::to_string(k_max_script_nesting) + " levels)";
  for (std::string (*const source)(i32) : {&parentheses, &sum}) {
    const std::string deepest = source(k_max_script_nesting);
    const std::string past = source(k_max_script_nesting + 1);
    INFO(past);

    const CompileCheck fits = check_compiles(deepest);
    INFO(fits.message);
    CHECK(fits.ok);
    const CompileCheck refused = check_compiles(past);
    CHECK_FALSE(refused.ok);
    CHECK(refused.line == 2u);
    CHECK(refused.message == refusal);

    // Loading a script keeps the same limit and says the same.
    ScriptContext context;
    ScriptId id;
    CHECK(context.load("deepest.luau", deepest, id) == Status::Ok);
    CHECK(context.load("past.luau", past, id) == Status::CompileError);
    CHECK(context.last_error().line == 2u);
    CHECK(context.last_error().message == refusal);
  }
}

TEST_CASE("scripting compile check: nothing of the source runs") {
  // A top level that raises, and one that never ends: loading the first is a runtime error and the
  // second a spent budget, and the check has nothing to say about either.
  constexpr std::string_view k_raises = "error('ran')\n";
  constexpr std::string_view k_endless = "while true do end\n";
  CHECK(check_compiles(k_raises).ok);
  CHECK(check_compiles(k_endless).ok);

  ScriptContext context;
  ScriptId id;
  CHECK(context.load("raises.luau", k_raises, id) == Status::RuntimeError);
  CHECK(context.load("endless.luau", k_endless, id) == Status::BudgetExceeded);
}

TEST_CASE("scripting typed API: the engine's own types load as definitions, all and one") {
  const schema::Registry& registry = schema::Registry::global();
  const std::string all = scripting::emit_type_definitions(registry.all());
  MESSAGE("types registered: " << registry.all().size() << ", definition file: " << all.size()
                               << " bytes");
  // Not the test schema alone: `schemas` is linked for this case.
  REQUIRE(registry.find("engine.doc.Attribution") != nullptr);
  REQUIRE(registry.find("engine.scene.Scene") != nullptr);

  // `actor` is a field of the attribution every command carries; `acter` is not.
  constexpr std::string_view k_reads = R"(--!strict
local function who(a: Attribution): string
  return a.actor
end
return who
)";
  constexpr std::string_view k_misreads = R"(--!strict
local function who(a: Attribution): string
  return a.acter
end
return who
)";
  const CheckResult reads = check_luau(all, k_reads);
  INFO(describe(reads.definition_errors));
  CHECK(reads.definitions_loaded);
  CHECK(reads.definition_errors.empty());
  INFO(describe(reads.diagnostics));
  CHECK(reads.diagnostics.empty());
  const CheckResult misreads = check_luau(all, k_misreads);
  REQUIRE(misreads.diagnostics.size() == 1u);
  CHECK(misreads.diagnostics[0].line == 3u);

  // One type is that type and what it holds, and loads on its own.
  const schema::TypeInfo* const one[] = {registry.find("engine.doc.Attribution")};
  const std::string attribution = scripting::emit_type_definitions(one);
  CHECK(attribution.find("declare extern type Attribution with") != std::string::npos);
  CHECK(attribution.find("-- engine.scene.Scene ") == std::string::npos);
  CHECK(attribution.size() < all.size());
  const CheckResult alone = check_luau(attribution, k_reads);
  INFO(describe(alone.definition_errors));
  CHECK(alone.definitions_loaded);
  CHECK(alone.definition_errors.empty());
  CHECK(alone.diagnostics.empty());

  // None is the engine API with no type: what a caller with no schema type to name asks for.
  const std::string api = scripting::emit_type_definitions({});
  CHECK(api.find("declare engine: {") != std::string::npos);
  CHECK(api.find("declare extern type") == std::string::npos);
}
