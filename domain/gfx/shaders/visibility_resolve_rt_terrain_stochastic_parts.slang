// **The layered ground by its parts** (roadmap R384; docs/experiments/resolve-build-up-ladder.md,
// "The layered ground by its parts"): a measurement module, never drawn by the engine. It is
// visibility_resolve_rt_terrain_stochastic (the traced layered-ground variant with stochastic mesh
// materials: the village's, and the forest's module without water) with TERRAIN_PARTS_OUT defined
// as the resolve's diagnose word, so gfx::k_resolve_diagnose_ground_parts (bit 30) and its code
// (bits 17 to 19) fold the layered ground's blend, detail, projection or lattice tiles
// out at the driver (terrain_material.slang). A flight swaps it in for the variant by a `--shaders`
// manifest naming the variant with this module's SPIR-V, and reads each fold's fragment binary and
// cold seconds as R382 read the ladder's rungs. The code 7 folds nothing: it counts what each
// pixel's read of the bounce's cache did, in place of its colour (R224; gi_cache.slang,
// docs/experiments/gi-cache-read.md, "R224: a pixel's read counted"). Every module the engine draws
// is compiled without the define, so it is the text it was. The diagnose constant is declared here,
// before the includes that read it, and visibility_resolve.slang skips its own declaration.
#define MATERIAL_STOCHASTIC 1
#define MATERIAL_TERRAIN 1
#define RESOLVE_RAY_SHADOWS 1
#define RESOLVE_HIT_SHADE_CALL 1
#define RESOLVE_DIAGNOSE_DECLARED 1
[vk::constant_id(283)] const uint k_resolve_diagnose = 0u;
#define TERRAIN_PARTS_OUT k_resolve_diagnose
#include "visibility_resolve.slang"
