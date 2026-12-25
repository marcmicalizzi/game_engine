// The collision's own copy of what its proxies are cut from (proxy_source.h;
// docs/subsystems/scene_collision.md, "The collision's own copy").

#include <core/log/log.h>
#include <domain/geometry/cluster_lod.h>
#include <domain/geometry/flora_species.h>
#include <systems/renderer/flora_motion.h>
#include <systems/renderer/scene.h>
#include <systems/scene_collision/proxy_source.h>

#include <algorithm>
#include <bit>
#include <cmath>

namespace engine::scene_collision {

namespace {

ENGINE_LOG_CATEGORY_DEFINE(log_proxy_source, "scene_collision.copy");

// A margin on the largest scale a floor is set by: an instance's `scale_max` and the cut's own
// largest scale are the same column lengths, but not necessarily the same float operations, so the
// floor stands a hundredth below the threshold the largest placement asks for.
constexpr f32 k_floor_margin = 1.01f;

constexpr u16 k_unmapped = 0xFFFFu;

// The largest of a mesh fit's three column lengths: the scale every placement of the mesh carries
// before its own (`SceneData::mesh_fit`, which a streamed placement's linear part is multiplied
// by).
f32 fit_scale(const renderer::SceneData& scene, u32 index) noexcept {
  if (index >= scene.mesh_fit.size()) return 1.0f;
  const Mat4& fit = scene.mesh_fit[index];
  return std::max(length(fit.c[0].xyz()), std::max(length(fit.c[1].xyz()), length(fit.c[2].xyz())));
}

}  // namespace

void ProxySource::clear() noexcept {
  meshes_.clear();
  clusters_.clear();
  emptied_.clear();
  points_.clear();
  sources_.clear();
  triangles_.clear();
  parts_.clear();
  counts_ = Counts{};
}

u32 ProxySource::add(const geometry::ClusterLodMesh& lod, const geometry::ClusterMeshPart& part,
                     const renderer::SourceMesh* tree, f32 least) {
  const geometry::ClusterMesh& merged = lod.mesh;
  Mesh out;
  out.first_cluster = clusters_.size();
  out.first_emptied = emptied_.size();
  out.floor = least;
  out.copied = true;
  const bool has_lod = lod.lod.size() == merged.clusters.size();
  // **A tree collides by its wood** (scene_collision.md, "What gets no body"), decided here once
  // rather than at every cut: it depends on the mesh, never on the scale.
  const std::span<const geometry::ClusterFileStructuralPart> structure =
      tree != nullptr ? std::span<const geometry::ClusterFileStructuralPart>(
                            tree->structural_parts.data(), tree->structural_parts.size())
                      : std::span<const geometry::ClusterFileStructuralPart>();
  const auto* species = tree != nullptr ? geometry::flora_species_info(tree->species) : nullptr;
  const auto kind = species != nullptr ? species->motion : geometry::FloraMotionKind::none;
  auto wooden = [&](u32 v) {
    const u32 at = v - part.first_vertex;
    return at < tree->motion_vertices.size() &&
           renderer::flora_part_collides(structure, tree->motion_vertices[at].part, kind);
  };
  u16 map[256];
  for (u32 c = 0; c < part.cluster_count; ++c) {
    const u32 index = part.first_cluster + c;
    if (index >= merged.clusters.size()) break;
    Cluster copy;
    if (has_lod) {
      const geometry::ClusterLodDesc& d = lod.lod[index];
      copy.own_error = d.own_error;
      copy.parent_error = d.parent_error;
    } else {
      if (c < part.first_leaf_cluster || c >= part.first_leaf_cluster + part.leaf_cluster_count)
        continue;
      copy.own_error = 0.0f;  // the leaves, at every threshold, as the cut takes them
      copy.parent_error = geometry::k_lod_terminal_error;
    }
    const geometry::ClusterDesc& cluster = merged.clusters[index];
    ++counts_.scene_clusters;
    counts_.scene_triangles += cluster.triangle_count;
    // No threshold at or above the floor selects a cluster whose parent's error is not above it.
    if (!(copy.parent_error > least)) continue;
    // A scene whose streams were released has none to copy (its log line says so).
    if (u64{cluster.triangle_offset} + cluster.triangle_count > merged.triangles.size() ||
        u64{cluster.vertex_offset} + cluster.vertex_count > merged.vertices.size())
      continue;
    copy.first_point = points_.size();
    copy.first_triangle = triangles_.size();
    std::fill(map, map + 256, k_unmapped);
    for (u32 t = 0; t < cluster.triangle_count; ++t) {
      const u32 packed = merged.triangles[cluster.triangle_offset + t];
      const u32 local[3] = {packed & 0xFFu, (packed >> 8) & 0xFFu, (packed >> 16) & 0xFFu};
      if (tree != nullptr &&
          !(wooden(cluster.vertex_offset + local[0]) && wooden(cluster.vertex_offset + local[1]) &&
            wooden(cluster.vertex_offset + local[2]))) {
        ++copy.left_out;
        continue;
      }
      u32 kept = 0;
      for (u32 k = 0; k < 3; ++k) {
        if (map[local[k]] == k_unmapped) {
          const u32 v = cluster.vertex_offset + local[k];
          map[local[k]] = static_cast<u16>(points_.size() - copy.first_point);
          points_.push_back(merged.vertices[v]);
          sources_.push_back(v < merged.vertex_source.size() ? merged.vertex_source[v] : v);
        }
        kept |= u32{map[local[k]]} << (8 * k);
      }
      triangles_.push_back(kept);
      const u32 first = cluster.vertex_offset + local[0] - part.first_vertex;
      parts_.push_back(tree != nullptr && first < tree->motion_vertices.size()
                           ? tree->motion_vertices[first].part
                           : u16{0});
    }
    copy.triangle_count = triangles_.size() - copy.first_triangle;
    if (copy.triangle_count == 0) {
      // No points were copied for it: only its count, if a tree's wood left anything out.
      if (copy.left_out != 0) {
        emptied_.push_back(Emptied{copy.own_error, copy.parent_error, copy.left_out});
        ++counts_.emptied;
      }
      continue;
    }
    counts_.triangles += copy.triangle_count;
    ++counts_.clusters;
    clusters_.push_back(copy);
  }
  out.cluster_count = clusters_.size() - out.first_cluster;
  out.emptied_count = emptied_.size() - out.first_emptied;
  ++counts_.meshes;
  meshes_.push_back(out);
  return meshes_.size() - 1;
}

void ProxySource::build(const renderer::SceneData& scene, f32 mesh_error_m) {
  clear();
  const geometry::ClusterMesh& merged = scene.lod.mesh;
  const u32 count = scene.parts.size();
  // What can have a body, and the largest scale it is placed at: the scene's own instances, but a
  // skinned one (it moves); a streamed entry's meshes, at the headroom over their fit. The terrain,
  // a water body and a far forest's tile get no body (scene_collision.md, "What gets no body").
  Vector<f32> largest;
  largest.resize(count, 0.0f);
  Vector<u8> placed;
  placed.resize(count, u8{0});
  for (u32 i = 0; i < scene.instances.size(); ++i) {
    const gfx::InstanceDesc& instance = scene.instances[i];
    if (instance.mesh >= count) continue;
    if (i < scene.instance_joints.size() && scene.instance_joints[i] != 0) continue;
    placed[instance.mesh] = 1;
    largest[instance.mesh] = std::max(largest[instance.mesh], instance.scale_max);
  }
  for (const renderer::StreamedPlacements& source : scene.streamed) {
    for (const u32 m : source.meshes) {
      if (m >= count) continue;
      placed[m] = 1;
      largest[m] = std::max(largest[m], k_copy_scale_headroom * fit_scale(scene, m));
    }
  }
  // A game's props that collide by their mesh (P45; docs: "Props"): placed by nothing at the
  // load, at whatever scale a module asks, so at the streamed entries' headroom over the fit.
  for (const renderer::SceneProp& prop : scene.props) {
    if (prop.mesh >= count || prop.collider.shape != renderer::PropShape::mesh) continue;
    placed[prop.mesh] = 1;
    largest[prop.mesh] =
        std::max(largest[prop.mesh], k_copy_scale_headroom * fit_scale(scene, prop.mesh));
  }
  if (scene.terrain_mesh < count) placed[scene.terrain_mesh] = 0;
  for (const renderer::FarForestTile& far : scene.far_forest.tiles)
    if (far.mesh < count) placed[far.mesh] = 0;
  for (u32 m = 0; m < count && m < scene.mesh_info.size(); ++m)
    if (scene.mesh_info[m].water.has_value()) placed[m] = 0;
  counts_.scene_float_bytes = u64{merged.vertices.size()} * sizeof(Vec3) +
                              u64{merged.triangles.size()} * sizeof(u32) +
                              u64{merged.vertex_source.size()} * sizeof(u32);
  for (u32 m = 0; m < count; ++m) {
    if (placed[m] == 0) {
      meshes_.push_back(Mesh{});
      continue;
    }
    const f32 scale = largest[m] > 0.0f ? largest[m] : k_copy_scale_headroom;
    const f32 least = mesh_error_m > 0.0f ? mesh_error_m / (scale * k_floor_margin) : 0.0f;
    const renderer::SourceMesh* tree =
        m < scene.sources.size() && scene.sources[m].has_motion() ? &scene.sources[m] : nullptr;
    (void)add(scene.lod, scene.parts[m], tree, least);
  }
  meshes_.shrink_to_fit();
  clusters_.shrink_to_fit();
  emptied_.shrink_to_fit();
  points_.shrink_to_fit();
  sources_.shrink_to_fit();
  triangles_.shrink_to_fit();
  parts_.shrink_to_fit();
  if (merged.vertices.empty() && !merged.clusters.empty()) {
    ENGINE_LOG_WARN(log_proxy_source, "the scene's float geometry was released before the copy",
                    log::field("meshes", count),
                    log::field("consequence", "placements have no collision"));
  }
  ENGINE_LOG_INFO(
      log_proxy_source, "the collision's own copy", log::field("bytes", bytes()),
      log::field("scene_float_bytes", counts_.scene_float_bytes),
      log::field("meshes", counts_.meshes), log::field("clusters", counts_.clusters),
      log::field("emptied", counts_.emptied), log::field("of_clusters", counts_.scene_clusters),
      log::field("triangles", counts_.triangles),
      log::field("of_triangles", counts_.scene_triangles), log::field("mesh_error_m", mesh_error_m),
      log::field("headroom", k_copy_scale_headroom));
}

// The sphere round the points a cluster kept (W272), from their box. A cluster's points are the
// run from its `first_point` to the next copied cluster's, or to the end: `add` appends them in
// cluster order and a cluster with no triangle copies none.
ProxySource::Sphere ProxySource::sphere(const Mesh& m, u32 cluster) const noexcept {
  const u32 at = m.first_cluster + cluster;
  if (cluster >= m.cluster_count || at >= clusters_.size()) return Sphere{};
  const u32 first = clusters_[at].first_point;
  const u32 end = at + 1 < clusters_.size() ? clusters_[at + 1].first_point : points_.size();
  if (first >= end || end > points_.size()) return Sphere{};
  Vec3 lo = points_[first];
  Vec3 hi = lo;
  for (u32 p = first + 1; p < end; ++p) {
    lo = min(lo, points_[p]);
    hi = max(hi, points_[p]);
  }
  Sphere s;
  s.center = (lo + hi) * 0.5f;
  s.radius = length(hi - lo) * 0.5f;
  return s;
}

u64 ProxySource::bytes() const noexcept {
  return u64{meshes_.capacity()} * sizeof(Mesh) + u64{clusters_.capacity()} * sizeof(Cluster) +
         u64{emptied_.capacity()} * sizeof(Emptied) + u64{points_.capacity()} * sizeof(Vec3) +
         u64{sources_.capacity()} * sizeof(u32) + u64{triangles_.capacity()} * sizeof(u32) +
         u64{parts_.capacity()} * sizeof(u16);
}

// ---- the tree over a cut mesh's clusters (W289)

namespace {

// The 18 low bits of `v` spread to every third bit of a u64 (the masks take 21).
u64 spread3(u64 v) noexcept {
  v &= 0x1FFFFFull;
  v = (v | (v << 32)) & 0x1F00000000FFFFull;
  v = (v | (v << 16)) & 0x1F0000FF0000FFull;
  v = (v | (v << 8)) & 0x100F00F00F00F00Full;
  v = (v | (v << 4)) & 0x10C30C30C30C30C3ull;
  v = (v | (v << 2)) & 0x1249249249249249ull;
  return v;
}

// The nodes a run of `count` clusters makes: a leaf, or a node and its two halves'.
u32 node_count(u32 count) noexcept {
  return count <= ClusterTree::k_leaf
             ? 1u
             : 1u + node_count(count / 2u) + node_count(count - count / 2u);
}

// A coordinate's 18-bit cell between `lo` and `hi` (0 where they meet). The clamp is written as
// comparisons so a NaN (a NaN centre, or an infinite one, whose bound makes `t` inf / inf) maps to
// cell 0: `std::clamp` hands a NaN back, and a NaN cast to an integer is undefined, which would
// make the order, and so the reads, the compiler's.
u64 cell18(f32 v, f32 lo, f32 hi) noexcept {
  if (!(hi > lo)) return 0;
  const f32 t = (v - lo) / (hi - lo);
  const f32 c = (t > 0.0f ? (t < 1.0f ? t : 1.0f) : 0.0f) * 262143.0f;
  return static_cast<u64>(c);
}

}  // namespace

void ClusterTree::build(const ProxySource& copy, const ProxySource::Mesh& mesh) {
  Vector<ProxySource::Sphere> made;
  made.reserve(mesh.cluster_count);
  for (u32 c = 0; c < mesh.cluster_count; ++c)
    made.push_back(copy.sphere(mesh, c));
  build(std::span<const ProxySource::Sphere>(made.data(), made.size()));
}

void ClusterTree::build(std::span<const ProxySource::Sphere> given) {
  nodes_.clear();
  order_.clear();
  spheres_.clear();
  const u32 n = static_cast<u32>(given.size());
  if (n == 0) return;
  spheres_.reserve(n);
  for (const ProxySource::Sphere& s : given)
    spheres_.push_back(s);
  const Vector<ProxySource::Sphere>& clusters = spheres_;
  Vec3 lo = clusters[0].center;
  Vec3 hi = lo;
  for (const ProxySource::Sphere& c : clusters) {
    lo = Vec3{std::min(lo.x, c.center.x), std::min(lo.y, c.center.y), std::min(lo.z, c.center.z)};
    hi = Vec3{std::max(hi.x, c.center.x), std::max(hi.y, c.center.y), std::max(hi.z, c.center.z)};
  }
  // A cluster's key: its sphere's size class first (the radius's float exponent), then the Morton
  // code of its centre, 18 bits an axis. A DAG's coarse clusters are few and wide and its fine ones
  // many and small; a node's test is widened by its largest sphere, so a leaf that held one coarse
  // cluster among fine ones would be read by every tile the coarse one reaches. By class first, a
  // leaf holds one class but at the runs' seams. The codes and the clusters' indices are sorted
  // together, the index breaking a tie, so the order is the same on every toolchain whatever its
  // sort does with equal keys.
  Vector<u64> keys;
  keys.reserve(n);
  for (u32 i = 0; i < n; ++i) {
    const Vec3 p = clusters[i].center;
    const u64 size_class = u64{std::bit_cast<u32>(clusters[i].radius) >> 23};
    keys.push_back((size_class << 54) | spread3(cell18(p.x, lo.x, hi.x)) |
                   (spread3(cell18(p.y, lo.y, hi.y)) << 1) |
                   (spread3(cell18(p.z, lo.z, hi.z)) << 2));
  }
  order_.resize(n);
  for (u32 i = 0; i < n; ++i)
    order_[i] = i;
  std::sort(order_.begin(), order_.end(),
            [&](u32 a, u32 b) { return keys[a] != keys[b] ? keys[a] < keys[b] : a < b; });
  // A leaf of `k_leaf` or fewer, halved by count above that.
  nodes_.reserve(node_count(n));
  nodes_.push_back(Node{});
  make(0, 0, n);
}

void ClusterTree::make(u32 node, u32 first, u32 count) {
  const Vector<ProxySource::Sphere>& clusters = spheres_;
  if (count <= k_leaf) {
    Node leaf;
    leaf.lo = clusters[order_[first]].center;
    leaf.hi = leaf.lo;
    for (u32 k = first; k < first + count; ++k) {
      const ProxySource::Sphere& c = clusters[order_[k]];
      leaf.lo = Vec3{std::min(leaf.lo.x, c.center.x), std::min(leaf.lo.y, c.center.y),
                     std::min(leaf.lo.z, c.center.z)};
      leaf.hi = Vec3{std::max(leaf.hi.x, c.center.x), std::max(leaf.hi.y, c.center.y),
                     std::max(leaf.hi.z, c.center.z)};
      leaf.radius = std::max(leaf.radius, c.radius);
    }
    leaf.first = first;
    leaf.count = count;
    nodes_[node] = leaf;
    return;
  }
  const u32 kids = static_cast<u32>(nodes_.size());
  nodes_.push_back(Node{});
  nodes_.push_back(Node{});
  const u32 half = count / 2u;
  make(kids, first, half);
  make(kids + 1u, first + half, count - half);
  const Node& a = nodes_[kids];
  const Node& b = nodes_[kids + 1u];
  Node inner;
  inner.lo = Vec3{std::min(a.lo.x, b.lo.x), std::min(a.lo.y, b.lo.y), std::min(a.lo.z, b.lo.z)};
  inner.hi = Vec3{std::max(a.hi.x, b.hi.x), std::max(a.hi.y, b.hi.y), std::max(a.hi.z, b.hi.z)};
  inner.radius = std::max(a.radius, b.radius);
  inner.first = kids;
  inner.count = 0;
  nodes_[node] = inner;
}

void ClusterTree::query(Vec3 scale, Quat rotation, Vec3 offset, f32 lo, f32 hi,
                        Vector<u32>& out) const {
  out.clear();
  if (nodes_.empty()) return;
  // The map from the mesh's frame to the tile's is linear, `rotate` of the scaled point, so a box
  // of centres goes to the box round its middle's image, as wide on each axis as the map's row of
  // absolute values times the half-extents.
  const Vec3 cx = rotate(rotation, Vec3{scale.x, 0.0f, 0.0f});
  const Vec3 cy = rotate(rotation, Vec3{0.0f, scale.y, 0.0f});
  const Vec3 cz = rotate(rotation, Vec3{0.0f, 0.0f, scale.z});
  const Vec3 ax{std::fabs(cx.x), std::fabs(cy.x), std::fabs(cz.x)};
  const Vec3 az{std::fabs(cx.z), std::fabs(cy.z), std::fabs(cz.z)};
  const f32 reach = std::max({std::fabs(scale.x), std::fabs(scale.y), std::fabs(scale.z)});
  const f32 at = std::fabs(offset.x) + std::fabs(offset.z);
  // The depth is the halving's: about log2(n / k_leaf) + 1, under 40 for any u32 count.
  u32 stack[64];
  u32 top = 0;
  stack[top++] = 0;
  while (top > 0) {
    const Node& node = nodes_[stack[--top]];
    const Vec3 mid{(node.lo.x + node.hi.x) * 0.5f, (node.lo.y + node.hi.y) * 0.5f,
                   (node.lo.z + node.hi.z) * 0.5f};
    const Vec3 half{(node.hi.x - node.lo.x) * 0.5f, (node.hi.y - node.lo.y) * 0.5f,
                    (node.hi.z - node.lo.z) * 0.5f};
    const Vec3 turned = rotate(rotation, Vec3{mid.x * scale.x, mid.y * scale.y, mid.z * scale.z});
    const Vec3 c = offset + turned;
    const f32 r = node.radius * reach;
    const f32 ex = ax.x * half.x + ax.y * half.y + ax.z * half.z + r;
    const f32 ez = az.x * half.x + az.y * half.y + az.z * half.z + r;
    // Past the rounding of the cut's own test (a few float steps of the largest term it sums) and
    // of this one, many times over: a node it keeps that holds no cluster costs a leaf's read.
    const f32 margin =
        1.0e-5f * (at + std::fabs(turned.x) + std::fabs(turned.z) + ex + ez) + 1.0e-4f;
    if (c.x + ex + margin < lo || c.x - ex - margin > hi || c.z + ez + margin < lo ||
        c.z - ez - margin > hi)
      continue;
    if (node.count != 0) {
      for (u32 k = node.first; k < node.first + node.count; ++k)
        out.push_back(order_[k]);
      continue;
    }
    stack[top++] = node.first + 1u;
    stack[top++] = node.first;
  }
  std::sort(out.begin(), out.end());
}

u64 ClusterTree::bytes() const noexcept {
  return u64{nodes_.capacity()} * sizeof(Node) + u64{order_.capacity()} * sizeof(u32) +
         u64{spheres_.capacity()} * sizeof(ProxySource::Sphere);
}

}  // namespace engine::scene_collision
