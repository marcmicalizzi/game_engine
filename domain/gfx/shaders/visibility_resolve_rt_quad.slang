// visibility_resolve_rt with the resolve's read of the cache shared across a quad (R299;
// gi_quad.slang, docs/experiments/gi-cache-read.md, "R299: a level's probes shared across a quad"):
// drawn with only where `renderer.gi.quad_share` is on and the device's fragment stage has the
// subgroup's ballot and shuffle, so every other pipeline keeps the module it had, to the byte.
#define RESOLVE_GI_QUAD 1
#include "visibility_resolve_rt.slang"
#include "gi_quad.slang"
