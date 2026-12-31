// visibility_resolve_water_terrain_stochastic with the reflection marched through the frame's own
// depth (R462; visibility_resolve_water_march.slang says why it is a module of its own).
#define RESOLVE_WATER_MARCH 1
#define RESOLVE_HIT_SHADE_CALL 1
#include "visibility_resolve_water_terrain_stochastic.slang"
