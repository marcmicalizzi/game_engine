// Size table for systems/bodies (ADR-0019). The component sits in the archetype row of every entity
// that is a rigid body, and the system keeps one slot beside it, walked every tick something moves.
#include <core/base/size_table.h>
#include <systems/bodies/bodies.h>

using namespace engine;

// A half extent, five floats, a shape and a motion, padded to a float.
ENGINE_EXPECT_SIZE(36, 4, bodies::Body);
// The slot: the transform (40), the record's id (16), the body's handle (8), what it was made from
// (36) and five bytes of tier and flags, padded to a double.
static_assert(bodies::BodySystem::bytes_per_entity() == 112,
              "size table: a followed entity's slot changed; update the table and bodies.md");
