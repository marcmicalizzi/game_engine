// Size table for systems/scene_collision (ADR-0019). Nothing here is per piece or per sample: a
// tile's pieces are the backend's compound and its heights plain floats. What a host hands the
// consumer every tick is the drawn ground's time, so that is what is pinned.
#include <core/base/size_table.h>
#include <systems/scene_collision/proxy_source.h>
#include <systems/scene_collision/scene_collision.h>

using namespace engine;

ENGINE_EXPECT_SIZE(32, 8, scene_collision::GroundTime);
// A copied cluster of the collision's own copy, kept for the consumer's life, one a cluster a cut
// can select of every mesh that can have a body (scene_collision.md, "The collision's own copy").
// 24 again since W286: W272 made it 40 with the sphere round its points, which only a cut to one
// tile of a mesh a kilometre across reads, so every scene paid 16 bytes a cluster for it.
ENGINE_EXPECT_SIZE(24, 4, scene_collision::ProxySource::Cluster);
// That sphere (W286; scene_collision.md, "The sphere only where it is read"): one a copied cluster
// of a mesh a cut instance places, kept by the mesh's tree for the consumer's life and read by
// every tile's cut of it before a triangle.
ENGINE_EXPECT_SIZE(16, 4, scene_collision::ProxySource::Sphere);
// A node of the tree over a cut mesh's copied clusters (W289; scene_collision.md, "A tile's cut
// reads its share"), walked by every tile's cut of the mesh and kept for the consumer's life, about
// one for every two of the mesh's clusters: the box round its clusters' centres, the largest of
// their spheres, and its run of the tree's order or its first child.
ENGINE_EXPECT_SIZE(36, 4, scene_collision::ClusterTree::Node);
// A door, kept per door and walked by `step_doors` every tick whether or not its tile is held: what
// a building's doors keep resident (scene_collision.md, "What props and doors keep resident").
// 88 since a door may come from a placed piece's declared leaf (S91): a 64-bit key from its place,
// the piece's turn (`base`) and where the leaf's middle stands through its thickness (`face_z`).
// Still 88 with `fixed` (2026-11-20), which sits in the padding after `open`. A streamed tile's
// doors go with their tile, so they are bounded by the ring; a scene's by its leaves.
ENGINE_EXPECT_SIZE(88, 8, scene_collision::DoorBody);
