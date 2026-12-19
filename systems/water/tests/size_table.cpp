// Size table for systems/water (ADR-0019). A body and its mesh are read once per scene, and the
// per-pixel numbers are a `gfx::ResolveMaterial`, which gfx's table pins. The one type the renderer
// copies per water mesh is the shading block; W241's two small types are below.
#include <core/base/size_table.h>
#include <domain/gfx/visibility_resolve.h>
#include <systems/water/live_levels.h>

using namespace engine;

ENGINE_EXPECT_SIZE(60, 4, gfx::WaterShading);

// W241: a live grid body's levels. A texel of the min/max pyramid (a cell's and a third more),
// which the pass that fits the levels on the card will mirror; and the grid it is read over,
// gfx::WaterLiveGrid less its two addresses.
ENGINE_EXPECT_SIZE(8, 4, water::LiveHeightRange);
ENGINE_EXPECT_SIZE(32, 4, water::LiveLevelGrid);
