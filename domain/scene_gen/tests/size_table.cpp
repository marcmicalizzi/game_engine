// Size table for domain/scene_gen (ADR-0019). A placement is the one record a generator makes per
// instance — a thousand ruins are some fifty thousand of them, made per tile a world activates and
// copied once into the scene's instances — so its stride is what a streamed tile's output costs.
#include <core/base/size_table.h>
#include <domain/scene_gen/scene_gen.h>
#include <domain/scene_gen/seat.h>

using namespace engine;

// The position, a `WorldPos` (24, ADR-0053), the rotation (16), the scale (12), the mesh (4), the
// tag (1) and seven bytes of the struct's own alignment, which the f64s make 8. It was 48 bytes,
// 4-aligned, while the position was a float32 `Transform3`'s (until 2026-10-06): 16 bytes more an
// instance a generator makes, which a tile copies once into the scene's instances.
// G301 (2026-12-15) adds the lift (a `GroundSlope`, 4) after the id, which the hand-off byte,
// the collider and the id had left no padding for, and the alignment rounds it to 72: 8 bytes more
// an instance, 64 KiB a 64 m tile of 1 m sward cells placed twice in the inner ring, for a patch
// whose base meets ground steeper than its tilt cap (docs/experiments/sward-on-steep-slopes.md).
ENGINE_EXPECT_SIZE(72, 8, scene_gen::Placement);
ENGINE_EXPECT_SIZE(8, 4, scene_gen::TileCoord);
// A ring's place, millimetres: centre and half-side.
ENGINE_EXPECT_SIZE(24, 8, scene_gen::RingPlace);
// **A seated placement's plane** (G201 stage 2; seat.h): the gradient of the ground under a tree's
// rim as two 16-bit words, the four bytes a placement keeps for the conformed foot (stage 3), on
// the host's instance beside the placement and never in it. G301's `Placement::lift` is the same
// type with another meaning: the rest of the ground's gradient past the plane a rotation lays.
ENGINE_EXPECT_SIZE(4, 2, scene_gen::GroundSlope);
