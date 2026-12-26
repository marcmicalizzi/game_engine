// What a stored chunk is made of, and what a cut walks (docs/subsystems/fracture.md, "Budgets").
#include "../src/cell.h"
#include "../src/sites.h"

#include <core/base/size_table.h>
#include <domain/fracture/fracture.h>

using namespace engine;
using namespace engine::fracture;

ENGINE_EXPECT_SIZE(40, 4, Chunk);
ENGINE_EXPECT_SIZE(24, 4, ChunkFace);
ENGINE_EXPECT_SIZE(16, 4, Facet);
ENGINE_EXPECT_SIZE(24, 8, Wide);
ENGINE_EXPECT_SIZE(96, 8, Corner);
ENGINE_EXPECT_SIZE(32, 8, fracture::Plane);  // core/math has an engine::Plane
ENGINE_EXPECT_SIZE(12, 4, CellFace);
ENGINE_EXPECT_SIZE(16, 4, Site);
