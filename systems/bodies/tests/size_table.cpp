// Size table for systems/bodies (ADR-0019). The component sits in the archetype row of every entity
// that is a rigid body, and the system keeps one slot beside it, walked every tick something moves.
#include <core/base/size_table.h>
#include <systems/bodies/bodies.h>

using namespace engine;

// A half extent, five floats, a shape, a motion and a flag, padded to a float, and the place it
// rested at.
ENGINE_EXPECT_SIZE(40, 4, bodies::Body);
// The slot: the transform (40), the record's id (16), the body's handle (8), what it was made from
// (40), its tier and three flags (4), padded to a double.
static_assert(bodies::BodySystem::bytes_per_entity() == 112,
              "size table: a followed entity's slot changed; update the table and bodies.md");
