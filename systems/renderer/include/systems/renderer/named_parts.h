#pragma once

// **What a picked pixel names** (G225; renderer.md, "Picking"; assets.md, "Named parts"): the
// named part of an imported glTF — a node of the file with a name and geometry — that a captured
// frame's id channel shows at a pixel, from the (instance, scene cluster) the channel holds and
// the map from a cluster to its part the mesh brought (`SourceMesh::cluster_named_part`). A
// cluster is one part's at every level of detail, because the builders build one DAG a primitive,
// so a coarse pixel names the node whose surface is there as a fine one does.

#include <core/base/types.h>
#include <core/containers/vector.h>

#include <span>
#include <string_view>

namespace engine::renderer {

class GpuScene;

struct PickedPart {
  u32 part = ~u32{0};  // the part's index in its mesh's table
  u32 mesh = ~u32{0};  // the scene mesh
  u32 node = 0;        // the glTF node it was
  std::string_view name;
  std::string_view extras;  // the node's `extras` as the file wrote them; empty for none
};

// The part instance `instance`'s cluster `cluster` (a scene cluster, as `CapturedFrame::ids` holds
// it) is; false for an instance of no mesh the load read whole, a mesh with no named parts and a
// cluster of no named node. The views point into the scene's data and live as long as it does.
bool picked_part(const GpuScene& scene, u32 instance, u32 cluster, PickedPart& out) noexcept;

// **The parts a captured frame shows**, one entry per (instance, part) some pixel of `ids`
// (`k_id_words` a pixel) names, in (instance, part) order: its pixels, and the scene clusters
// those pixels name, ascending — a census of the frame by part, and the pick of a client that
// reads the id channel itself, whose pixel's cluster is in exactly one entry of its instance.
struct FramePart {
  u32 instance = 0;
  u32 part = 0;
  u32 pixels = 0;
  Vector<u32> clusters;
};
void frame_parts(const GpuScene& scene, std::span<const u32> ids, Vector<FramePart>& out);

}  // namespace engine::renderer
