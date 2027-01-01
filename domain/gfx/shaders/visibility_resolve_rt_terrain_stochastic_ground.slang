// **A pixel class in a module of its own** (roadmap R373; docs/subsystems/renderer.md, "The resolve
// by pixel class"; docs/experiments/resolve-in-passes.md, "A class in a module of its own"): the
// material resolve compiled for one class of one variant, the class folded by slangc through
// RESOLVE_FOLD_CLASS (the class plus one, `resolve_class_folded` in visibility_resolve.slang) where
// the class pipelines of `renderer.resolve.class_fold` fold it at the driver from the variant's whole
// module. Drawn only under `renderer.resolve.class_module` (off), by the class's depth-equal draw;
// same entry points (vs_fullscreen, fs_resolve) and same ResolveParams.
// The traced, layered-ground variant with stochastic mesh materials (the village's, and the
// forest's module without water): ground class (k_resolve_class_ground + 1).
#define MATERIAL_STOCHASTIC 1
#define MATERIAL_TERRAIN 1
#define RESOLVE_RAY_SHADOWS 1
#define RESOLVE_HIT_SHADE_CALL 1
#define RESOLVE_FOLD_CLASS 3u
#include "visibility_resolve.slang"
