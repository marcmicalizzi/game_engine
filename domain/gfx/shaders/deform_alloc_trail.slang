// The deform_alloc module of a session that keeps the walker's trail (W222; renderer.trail.enabled at load):
// deform_alloc.slang compiled with FIELD_TRAIL, so the field block names the trail's words and the pool pass
// reads its cells (deform.slang, `trail_lean`) and the rest test keeps the window's instances posed
// (field_rest.slang). Same entry points and parameters; a session with the switch off at load runs
// the plain module, the base's bytes (docs/experiments/trail-in-cover.md).
#define FIELD_TRAIL 1
#include "deform_alloc.slang"
