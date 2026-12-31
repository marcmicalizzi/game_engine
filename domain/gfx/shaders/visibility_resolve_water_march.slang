// visibility_resolve_water with the reflection marched through the frame's own depth (R462;
// water.md, "Reflections without rays"; water_march.slang): same entry points (vs_fullscreen,
// fs_resolve) and same ResolveParams. A module of its own and not a branch in the untraced water
// modules, so that those are the bytes they were: the renderer draws with this one only while
// `renderer.water.march_steps` is over 0 (off) and the resolve traces nothing.
#define RESOLVE_WATER_MARCH 1
#define RESOLVE_HIT_SHADE_CALL 1
#include "visibility_resolve_water.slang"
