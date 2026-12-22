// Size table for systems/deformation (ADR-0019). The component sits in the archetype row of every
// entity that is a deformable volume, and the system keeps one slot beside it. Neither is walked in
// a tick; both are per entity, which is why they are held here.
#include <core/base/size_table.h>
#include <systems/deformation/deformation.h>

using namespace engine;

// The volume's id, a role and a flag, padded to the id's word.
ENGINE_EXPECT_SIZE(24, 8, deformation::DeformableVolume);
// The slot: the transform (40), the entity's id (16), what the cage was made from (24), the cage's
// handle (8), a tier and two flags (3), padded.
static_assert(deformation::DeformationSystem::bytes_per_entity() == 96,
              "size table: a followed entity's slot changed; update the table and deformation.md");
