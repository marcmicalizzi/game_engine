// The step over the wet workgroups alone (roadmap W403; docs/subsystems/water_live.md, "Only the wet
// workgroups"): water_step.slang's own text with WATER_WET_GROUPS defined, which adds mark_main, has
// update_main read its workgroup from mark_main's list, and has prime_main and update_main keep each
// workgroup's occupancy. A module of its own, not a flag or a specialization constant, so the plain
// module's text, bytes and pipelines are what they were.
//
// Compiled with `-fp-mode precise` as water_step.slang is, and from the same lines, so a cell this
// form steps takes the same operations in the same order as in the other.
#define WATER_WET_GROUPS 1
#include "water_step.slang"
