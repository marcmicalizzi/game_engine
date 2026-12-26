// The reference path tracer of a scene whose ground water wets (roadmap R344; docs/subsystems/
// renderer.md, "Reference renderer"): path_trace.slang with the ground's wetness read at every vertex
// on ground (path_trace_wet.slang) and the terrain's layered material, so one module serves a wet
// scene whatever its ground is made of. `renderer::ReferenceRenderer` takes it where the scene has a
// shore record or a live body; every other scene keeps the module it had, whose text the reading
// leaves token for token.
#define PATH_TRACE_WATER 1
#define MATERIAL_TERRAIN 1
#include "path_trace.slang"
