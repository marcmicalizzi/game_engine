// A build without the scripting capability registers no `script.*` method (script_methods.h).

#include "script_methods.h"

namespace engine::host {

void add_script_methods(protocol::Dispatcher&) {}

}  // namespace engine::host
