// Size table for domain/perception (ADR-0019, docs/plan/11-performance-principles.md §11.2).
//
// The hot types are the ones a resolve walks: `Listener`, one per listener handed in for every
// event (32 bytes: an id, a position, a region, a threshold and a tier, two to a cache line), and
// `Heard`, one per listener that heard (16 bytes, four to a line, sorted by id). `SoundSource` is
// one per event. The flood's own per-region scratch is private to `Hearing`: 24 bytes a region of
// the graph's node array, touched only for the regions a flood reaches.

#include <core/base/size_table.h>
#include <domain/perception/perception.h>

using namespace engine;
using namespace engine::perception;

ENGINE_EXPECT_SIZE(32, 8, Listener);
ENGINE_EXPECT_SIZE(16, 8, Heard);
ENGINE_EXPECT_SIZE(20, 4, SoundSource);
// The payload the bus copies for each sound: a position (24), an id (16), a level and a budget
// (4 and 4) and a tag (8). It has no padding, and must have none: the delivery hash reads its
// bytes.
ENGINE_EXPECT_SIZE(56, 8, Sound);
ENGINE_EXPECT_SIZE(24, 8, PointCm);
ENGINE_EXPECT_SIZE(16, 4, HearingConfig);
ENGINE_EXPECT_SIZE(24, 4, HearingResult);
