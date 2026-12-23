// Size table for domain/mesh_ground (ADR-0019). A ground is one of these a triangle, and a query
// reads each one its cell lists: nine float32, the x, z and y of three corners.
#include <core/base/size_table.h>
#include <domain/mesh_ground/mesh_ground.h>

using namespace engine;

ENGINE_EXPECT_SIZE(36, 4, mesh_ground::GroundTriangle);
