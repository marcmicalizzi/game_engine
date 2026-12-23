#pragma once

// **The collision's own copy of what its proxies are cut from** (T138; scene_collision.md, "The
// collision's own copy"). A proxy is a mesh's cluster DAG cut at `mesh_error_m` over its largest
// scale (scene_collision.h), and until T138 every cut read the scene's merged float positions,
// packed triangles and per-vertex source indices — about 2.1 GB on the forest's staging, kept for
// the whole session by any host with a walker. This holds only what a cut can select: for every
// mesh that can have a body, the clusters whose parent's error is above the smallest threshold a
// placement of it will ask for (`Mesh::floor`), and of those only the triangles that stay in a
// proxy — for a mesh with the motion contract, its wood (`renderer::flora_part_collides`) — with
// the positions and weld keys of the vertices they use. A host builds it **before** anything gives
// the scene's floats back (`renderer::release_uploaded_streams`, `attach_page_source`) and hands it
// to `SceneCollision::create`; a proxy cut from it is the proxy the scene's own floats give, word
// for word, whenever the threshold is at or above the mesh's floor.
//
// **The floor.** A cut selects a cluster when its own error is within the threshold and its
// parent's is not, so every cluster a threshold `t` selects has a parent's error above `t`, and
// keeping the clusters whose parent's error is above `floor` keeps every cut at `t >= floor`. The
// threshold is `mesh_error_m` over the placement's largest scale, so the floor is set by the
// largest scale a mesh will be placed at: the scene's own instances of it say theirs, and a
// streamed entry's tile, which the load cannot see, is allowed `k_copy_scale_headroom` times the
// mesh's fit. A placement larger than that is cut at the floor instead — coarser than
// `mesh_error_m` by the ratio — and counted (`Stats::proxies_coarsened`).

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/math.h>

#include <span>

namespace engine::geometry {
struct ClusterLodMesh;
struct ClusterMeshPart;
}  // namespace engine::geometry
namespace engine::renderer {
struct SceneData;
struct SourceMesh;
}  // namespace engine::renderer

namespace engine::scene_collision {

// How much larger than its fit a streamed entry may place a mesh and still have its proxy cut at
// exactly `mesh_error_m` (above, "The floor"): four times, past every scatter range and tree
// recipe in the tree, for a copy that holds the clusters two levels finer than the default cut.
inline constexpr f32 k_copy_scale_headroom = 4.0f;

class ProxySource {
 public:
  // One copied cluster: its DAG errors (a mesh with no DAG copies its leaves as `0` and the
  // terminal error, so every threshold selects them), its run of `points` and of `triangles`, and
  // how many of its triangles a tree's wood left out (the cut counts them as it selects it). 24
  // bytes: the sphere W272 kept here for a cut to one tile is a cut mesh's alone since W286
  // (`Sphere`, kept by its `ClusterTree`), so a scene of meshes that are not cut keeps none.
  struct Cluster {
    f32 own_error = 0.0f;
    f32 parent_error = 0.0f;
    u32 first_point = 0;
    u32 first_triangle = 0;
    u32 triangle_count = 0;
    u32 left_out = 0;
  };
  // **The sphere round a copied cluster's points**, in its mesh's frame (W272): a cut to one tile
  // of a mesh a kilometre across passes over every cluster whose sphere does not reach the tile
  // without reading a point of it. Only a cut to a tile reads it, so it is made from the copy's
  // points (`sphere`) for the meshes a cut instance places, when their trees are built, and kept
  // there (W286; scene_collision.md, "The sphere only where it is read").
  struct Sphere {
    Vec3 center{};
    f32 radius = 0.0f;
  };
  // A cluster a proxy keeps none of, but a tree's wood left triangles out of: all the cut needs of
  // it is that count when it selects it. Most of a tree's clusters are leaves and twigs, so they
  // are kept apart, at 12 bytes against a `Cluster`'s 24.
  struct Emptied {
    f32 own_error = 0.0f;
    f32 parent_error = 0.0f;
    u32 left_out = 0;
  };
  // One mesh's runs of `clusters` and `emptied`, and the smallest threshold it cuts exactly.
  // `copied` false: the mesh gets no body (the terrain's, a water body's, a far forest tile's, one
  // nothing places).
  struct Mesh {
    u32 first_cluster = 0;
    u32 cluster_count = 0;
    u32 first_emptied = 0;
    u32 emptied_count = 0;
    f32 floor = 0.0f;
    bool copied = false;
  };
  // What `build` measured, for its log line and the tests.
  struct Counts {
    u32 meshes = 0;    // copied
    u32 clusters = 0;  // copied with triangles, of `scene_clusters` in the copied meshes
    u32 emptied = 0;   // copied for their left-out count alone
    u64 scene_clusters = 0;
    u64 triangles = 0;  // copied, of `scene_triangles` in the copied meshes
    u64 scene_triangles = 0;
    u64 scene_float_bytes = 0;  // what the scene's float streams held when it was built
  };

  // Every mesh of `scene` that can have a body, at `mesh_error_m`, from the scene's float streams:
  // call it before they are released. A scene whose floats are gone already copies nothing and
  // says so in its log line; its placements then have no body.
  void build(const renderer::SceneData& scene, f32 mesh_error_m);
  // One mesh into this copy at its end, cut exactly at every threshold at or above `least` (its
  // `Mesh::floor`); returns its index. `tree`: a mesh with the motion contract, which keeps its
  // wood. A tile's own mesh (`SceneCollision::tile_proxy_for`) is copied this way, into scratch, at
  // the one threshold asked.
  u32 add(const geometry::ClusterLodMesh& lod, const geometry::ClusterMeshPart& part,
          const renderer::SourceMesh* tree, f32 least);
  void clear() noexcept;

  // The mesh at `index`, or null past the end or for one not copied.
  const Mesh* mesh(u32 index) const noexcept {
    return index < meshes_.size() && meshes_[index].copied ? &meshes_[index] : nullptr;
  }
  std::span<const Cluster> clusters(const Mesh& m) const noexcept {
    return {clusters_.data() + m.first_cluster, m.cluster_count};
  }
  std::span<const Emptied> emptied(const Mesh& m) const noexcept {
    return {emptied_.data() + m.first_emptied, m.emptied_count};
  }
  // Cluster `cluster` of `m`'s sphere: the middle and half the diagonal of the box round the
  // points it kept, the floats W272 kept beside it.
  Sphere sphere(const Mesh& m, u32 cluster) const noexcept;
  // A copied vertex's position, in its mesh's frame, and its weld key (the scene's source index).
  std::span<const Vec3> points() const noexcept { return {points_.data(), points_.size()}; }
  std::span<const u32> sources() const noexcept { return {sources_.data(), sources_.size()}; }
  // A copied triangle: three 8-bit corners into its cluster's run of points, packed as the scene's
  // are; and the flora part of its first corner (0 for a mesh with no motion contract).
  std::span<const u32> triangles() const noexcept { return {triangles_.data(), triangles_.size()}; }
  std::span<const u16> parts() const noexcept { return {parts_.data(), parts_.size()}; }

  // What it holds on the host, by capacity.
  u64 bytes() const noexcept;
  const Counts& counts() const noexcept { return counts_; }

 private:
  Vector<Mesh> meshes_;
  Vector<Cluster> clusters_;
  Vector<Emptied> emptied_;
  Vector<Vec3> points_;
  Vector<u32> sources_;
  Vector<u32> triangles_;
  Vector<u16> parts_;
  Counts counts_;
};

// **A cut mesh's clusters as a tree** (W289; scene_collision.md, "A tile's cut reads its share").
// A tile's cut of a mesh reaching more tiles than a ring holds (`SceneCollision::Clip`) wants the
// clusters whose sphere, put where the piece stands, reaches the tile's square; until W289 it put
// every cluster of the copy there to find them, so a tile's build cost the mesh's clusters — a
// city's ground tens of kilometres across is millions — and not the tile's share. This is a tree
// over one copied mesh's clusters, built once beside the copy for each mesh a cut instance places:
// leaves of up to `k_leaf` clusters ordered by their spheres' size class and then their centres'
// Morton codes, each node the box
// round its clusters' centres and the largest of their spheres, in the mesh's own frame, so one
// tree serves every instance and every tile. `query` hands back, ascending, every cluster whose
// sphere the cut's own test could find reaching the tile, and a few more; the cut then makes its
// own test on each, so the triangles it keeps are the ones it kept reading every cluster, in the
// same order: the tree decides only which clusters are read.
class ClusterTree {
 public:
  static constexpr u32 k_leaf = 4;
  struct Node {
    Vec3 lo{};  // the box round its clusters' centres, in the mesh's frame
    Vec3 hi{};
    f32 radius = 0.0f;  // the largest of their spheres
    u32 first = 0;  // a leaf: its run of `order`; an inner node: its first child, then the second
    u32 count = 0;  // a leaf's clusters; 0 an inner node
  };

  // Over mesh `mesh` of `copy`, whose clusters' spheres it makes from the copy's points and keeps
  // (W286: the copy holds none). Deterministic: a function of the clusters' centres and radii alone
  // (the codes sorted with the cluster's index breaking a tie), whatever the toolchain.
  void build(const ProxySource& copy, const ProxySource::Mesh& mesh);
  // The same over spheres given as they are, one a cluster: what the first form calls, and what a
  // case hands a cluster no copy would (a NaN or an infinite centre).
  void build(std::span<const ProxySource::Sphere> spheres);
  // The spheres it was built over, by cluster: what the cut's own test of a cluster reads.
  std::span<const ProxySource::Sphere> spheres() const noexcept {
    return {spheres_.data(), spheres_.size()};
  }
  // Into `out`, ascending: the clusters (indices into `copy.clusters(mesh)`) whose sphere, its
  // centre scaled by `scale`, turned by `rotation` and moved by `offset`, its radius times the
  // largest axis of `scale`, may reach [`lo`, `hi`] in x and in z — a node's bound is widened by a
  // margin past the float rounding of the cut's own test, so no cluster that test passes is left
  // out. `out` is cleared first and grows only past its capacity.
  void query(Vec3 scale, Quat rotation, Vec3 offset, f32 lo, f32 hi, Vector<u32>& out) const;
  // What it holds on the host, by capacity.
  u64 bytes() const noexcept;
  u32 nodes() const noexcept { return nodes_.size(); }

 private:
  void make(u32 node, u32 first, u32 count);
  Vector<Node> nodes_;
  Vector<u32> order_;
  Vector<ProxySource::Sphere> spheres_;
};

}  // namespace engine::scene_collision
