// Size table for systems/renderer (ADR-0019): the types the renderer mirrors on the GPU itself
// rather than through `gfx` — the pair expansion's and the opaque shadow proxy's bake's push
// constants (gpu_scene.h; pair_expand.slang, alpha_coverage.slang) and the overlay's vertex
// (overlay.h; overlay.slang's five words), the eye adaptation's state and parameters (exposure.h,
// exposure_pass.h; exposure.slang) and the accumulation's parameters (accumulation_pass.h;
// accumulate.slang; review A8, batch 68). A change to one is a change to its shader in the same
// commit.
#include "../src/accumulation_pass.h"
#include "../src/exposure_pass.h"
#include "../src/sun_alternate.h"
#include "../src/white_balance_pass.h"

#include <core/base/size_table.h>
#include <systems/renderer/edge_filter.h>
#include <systems/renderer/exposure.h>
#include <systems/renderer/glare.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/live_fit.h>
#include <systems/renderer/overlay.h>

using namespace engine;

ENGINE_EXPECT_SIZE(40, 8, renderer::PairExpandParams);
ENGINE_EXPECT_SIZE(64, 8, renderer::AlphaCoverageParams);
ENGINE_EXPECT_SIZE(20, 4, renderer::OverlayVertex);
ENGINE_EXPECT_SIZE(32, 4, renderer::ExposureState);
ENGINE_EXPECT_SIZE(96, 8, renderer::ExposureParams);
// R391: the white balance's block (the encode reads its rows) and the sky dispatch's parameters.
ENGINE_EXPECT_SIZE(272, 4, renderer::WhiteBalanceBlock);
ENGINE_EXPECT_SIZE(144, 8, renderer::WhiteBalanceParams);
ENGINE_EXPECT_SIZE(32, 8, renderer::EdgeView);  // R478: a view as the edge filter reads it
ENGINE_EXPECT_SIZE(224, 8, renderer::AccumulateParams);  // R317: the second witness's state
// W241: the live bodies' fitted levels (live_fit.h; live_fit.slang): a transition, a body's
// addresses and its pyramid's levels, and the pass's push block.
ENGINE_EXPECT_SIZE(32, 4, renderer::LiveFitTransition);
ENGINE_EXPECT_SIZE(104, 8, renderer::LiveFitBody);
ENGINE_EXPECT_SIZE(32, 8, renderer::LiveFitPush);
// R162: the sun's alternating rays' block a view (sun_alternate.slang).
ENGINE_EXPECT_SIZE(56, 8, renderer::SunAlternateParams);
// R473: a view of the glare's chain, and one of its images (glare.slang).
ENGINE_EXPECT_SIZE(192, 8, renderer::GlareView);
ENGINE_EXPECT_SIZE(16, 4, renderer::GlareLevel);
