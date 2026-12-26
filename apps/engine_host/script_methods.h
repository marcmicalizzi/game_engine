#pragma once

// engine-host's `script.*` methods (roadmap G49; docs/subsystems/scripting.md, "Checking a script
// before it runs"): the typed API as a Luau definition file, and a script checked without running
// it. The host registers them because `foundation/scripting` is below the protocol and may not
// depend on it. Both are reads: they touch no session, no document and no file, and neither runs
// any of a script.
//
// `script.check` compiles and says so: `types_checked` is false in every answer, because Luau's
// type checker is linked into nothing the engine ships. A client that reads that field needs no
// change if the host comes to carry it.

#include <domain/protocol/rpc.h>

namespace engine::host {

// Registers script.types and script.check. In a build without the scripting capability this is
// script_methods_off.cpp's empty body, and the host answers both "method not found"
// (CMakeLists.txt chooses the source, so no `#if` does).
void add_script_methods(protocol::Dispatcher& dispatcher);

}  // namespace engine::host
