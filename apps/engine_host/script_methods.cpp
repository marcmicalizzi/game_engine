#include "script_methods.h"

#include <core/containers/vector.h>
#include <core/schema/type_info.h>
#include <foundation/scripting/compile_check.h>
#include <foundation/scripting/type_definitions.h>

#include <schemas/script_methods.h>
#include <string>
#include <utility>

namespace engine::host {

namespace {

// The longest source `script.check` takes: far past any script a person or an agent writes, and a
// bound on what one read can make the host do, since any role may call it.
constexpr usize k_max_source = usize{1} << 20;

// The definitions `params` asks for, or false and the error naming a type there is none of. Reads
// the schema registry, which is filled before main and only read after it, and nothing else of the
// process's.
bool write_definitions(const ScriptTypesParams& params, ScriptTypesResult& out,
                       protocol::RpcError& error) {
  const schema::Registry& registry = schema::Registry::global();
  if (!params.types.has_value()) {
    out.definitions = scripting::emit_type_definitions(registry.all());
    return true;
  }
  Vector<const schema::TypeInfo*> types;
  for (const std::string& name : *params.types) {
    const schema::TypeInfo* type = registry.find(name);
    if (type == nullptr) {
      error = protocol::make_error(protocol::codes::k_not_found, "no schema type " + name);
      return false;
    }
    types.push_back(type);
  }
  out.definitions = scripting::emit_type_definitions({types.data(), types.size()});
  return true;
}

bool script_types(protocol::Context& ctx, const ScriptTypesParams& params, ScriptTypesResult& out,
                  protocol::RpcError& error) {
  // Every type the host has is a large file to write, and none of it is the host's state.
  bool written = false;
  protocol::without_dispatch_lock(ctx, [&] { written = write_definitions(params, out, error); });
  return written;
}

bool script_check(protocol::Context& ctx, const ScriptCheckParams& params, ScriptCheckResult& out,
                  protocol::RpcError& error) {
  if (params.source.size() > k_max_source) {
    error = protocol::make_error(protocol::codes::k_invalid_argument,
                                 "the source is " + std::to_string(params.source.size()) +
                                     " bytes; script.check takes at most " +
                                     std::to_string(k_max_source));
    return false;
  }
  // The compiler reads the request's own text and nothing of the host's.
  scripting::CompileCheck check;
  protocol::without_dispatch_lock(ctx, [&] { check = scripting::check_compiles(params.source); });
  out.ok = check.ok;
  out.types_checked = false;
  out.path = params.path;
  if (!check.ok) {
    ScriptDiagnostic diagnostic;
    diagnostic.line = check.line;
    diagnostic.message = std::move(check.message);
    out.diagnostics.push_back(std::move(diagnostic));
  }
  return true;
}

}  // namespace

void add_script_methods(protocol::Dispatcher& dispatcher) {
  dispatcher.add(protocol::read_only(
      protocol::method<ScriptTypesParams, ScriptTypesResult, &script_types>(
          "script.types",
          "The typed API as a Luau definition file: the engine API content logic sees, and the "
          "schema types named (all of them without `types`) with their fields. Not the console's "
          "`engine`, whose functions are engine.methods' list.")));
  dispatcher.add(protocol::read_only(
      protocol::method<ScriptCheckParams, ScriptCheckResult, &script_check>(
          "script.check",
          "Whether a Luau script compiles, and the line and words of its first error, without "
          "running any of it. A script that does not compile is an answer, not a failed call. "
          "No types are checked, which `types_checked` says.")));
}

}  // namespace engine::host
