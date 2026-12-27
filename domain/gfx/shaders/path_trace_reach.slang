// **What a frame's rays reach** (W430; docs/experiments/residency-manager-design.md, "Stages, in
// build order", row 0; systems/renderer/include/systems/renderer/reach_rays.h): path_trace.slang's
// paths against the structures the frame just built, marking the scene cluster of every hit by the
// kind of ray that made it — the camera's, a light's shadow ray, a bounce — and writing no picture.
// The frame's own passes are left as they are: a store at every hit in the modules that draw would
// be there in every frame, and this one runs only in the census's second pass. One module serves a
// plain ground and a layered one; a wet ground is traced dry, since a film moves a bounce's
// direction and not what stands there to be hit.
#define PATH_TRACE_REACH 1
#define MATERIAL_TERRAIN 1
#include "path_trace.slang"
