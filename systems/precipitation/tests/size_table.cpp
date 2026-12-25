// Size table for systems/precipitation (ADR-0019): the block shaders/rain.slang mirrors. A change to
// one is a change to the other in the same commit.
#include <core/base/size_table.h>
#include <systems/precipitation/precipitation.h>

#include <cstddef>

using namespace engine;

ENGINE_EXPECT_SIZE(912, 8, precipitation::RainParams);
static_assert(offsetof(precipitation::RainParams, rect) == 128);
static_assert(offsetof(precipitation::RainParams, lattice) == 160);
static_assert(offsetof(precipitation::RainParams, seed) == 240);
static_assert(offsetof(precipitation::RainParams, levels) == 256);
static_assert(offsetof(precipitation::RainParams, visibility) == 320);
static_assert(offsetof(precipitation::RainParams, overhead) == 352);
static_assert(offsetof(precipitation::RainParams, drops) == 400);
