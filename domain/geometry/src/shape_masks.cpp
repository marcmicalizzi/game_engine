// Masks from a mesh's own shape (shape_masks.h; geometry.md, "Shape masks").
#include <core/hash/hash.h>
#include <core/math/portable_trig.h>
#include <domain/geometry/shape_masks.h>
#include <foundation/io/vfs.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

namespace engine::geometry {

namespace {

constexpr f64 k_pi = 3.14159265358979323846;
constexpr u32 k_none = ~0u;
// A corner's rays leave from a little way into its triangle, so a wall that meets the triangle at
// the vertex is in front of them and not in their plane: this share of the openness radius, and
// never past half way to the triangle's middle.
constexpr f64 k_inset_share = 0.05;

bool fail(std::string* error, std::string message) {
  if (error != nullptr) *error = std::move(message);
  return false;
}

// The angle whose sine and cosine are in the ratio y : x, -pi to pi, the same bits everywhere.
f64 angle_of(f64 y, f64 x) {
  return static_cast<f64>(portable_atan2(static_cast<f32>(y), static_cast<f32>(x)));
}

// How much of the segment ab lies inside the ball about `centre`.
f64 length_in_ball(P3 a, P3 b, P3 centre, f64 radius) {
  const P3 ab = b - a;
  const f64 length = length_of(ab);
  if (!(length > 0.0)) return 0.0;
  const P3 along = ab * (1.0 / length);
  const P3 to_centre = centre - a;
  const f64 middle = dot(to_centre, along);
  const P3 off = to_centre - along * middle;
  const f64 half2 = radius * radius - dot(off, off);
  if (!(half2 > 0.0)) return 0.0;
  const f64 half = std::sqrt(half2);
  const f64 from = middle - half > 0.0 ? middle - half : 0.0;
  const f64 to = middle + half < length ? middle + half : length;
  return to > from ? to - from : 0.0;
}

u32 unorm8(f32 value) noexcept {
  const f32 clamped = value > 0.0f ? (value < 1.0f ? value : 1.0f) : 0.0f;  // a NaN reads 0
  return static_cast<u32>(clamped * 255.0f + 0.5f);
}

}  // namespace

u32 pack_shape_mask(const ShapeMask& mask) noexcept {
  return unorm8(mask.convexity) | (unorm8(mask.concavity) << 8u) | (unorm8(mask.openness) << 16u);
}

ShapeMask unpack_shape_mask(u32 word) noexcept {
  ShapeMask mask;
  mask.convexity = static_cast<f32>(word & 255u) / 255.0f;
  mask.concavity = static_cast<f32>((word >> 8u) & 255u) / 255.0f;
  mask.openness = static_cast<f32>((word >> 16u) & 255u) / 255.0f;
  return mask;
}

void build_shape_edges(const MeshSurface& surface, ShapeEdges& out) {
  out = ShapeEdges{};
  const u32 triangles = surface.triangle_count();
  out.position.resize(surface.welded);
  for (u32 v = 0; v < surface.positions.size(); ++v)
    out.position[surface.weld[v]] = surface.positions[v];

  // The triangles at each welded vertex, ascending.
  const auto welded_corner = [&](u32 corner) { return surface.weld[surface.indices[corner]]; };
  out.corner_offset.resize(surface.welded + 1u, 0u);
  for (u32 c = 0; c < triangles * 3u; ++c)
    ++out.corner_offset[welded_corner(c) + 1u];
  for (u32 w = 0; w < surface.welded; ++w)
    out.corner_offset[w + 1u] += out.corner_offset[w];
  out.corners.resize(triangles * 3u);
  Vector<u32> filled(out.corner_offset);
  for (u32 c = 0; c < triangles * 3u; ++c)
    out.corners[filled[welded_corner(c)]++] = c;

  // Every triangle side as (its two welded vertices, the corner it leaves from), sorted: a run of
  // one pair is one edge.
  struct Side {
    u64 key;
    u32 corner;
  };
  Vector<Side> sides;
  sides.reserve(triangles * 3u);
  for (u32 t = 0; t < triangles; ++t) {
    const u32 first_corner = t * 3u;
    const u32 w[3] = {welded_corner(first_corner), welded_corner(first_corner + 1u),
                      welded_corner(first_corner + 2u)};
    if (w[0] == w[1] || w[1] == w[2] || w[2] == w[0] || !(surface.face_area[t] > 0.0)) continue;
    for (u32 k = 0; k < 3; ++k) {
      const u32 a = w[k];
      const u32 b = w[(k + 1u) % 3u];
      const u64 low = a < b ? a : b;
      const u64 high = a < b ? b : a;
      sides.push_back(Side{(low << 32) | high, t * 3u + k});
    }
  }
  std::sort(sides.begin(), sides.end(), [](const Side& x, const Side& y) {
    return x.key != y.key ? x.key < y.key : x.corner < y.corner;
  });
  out.edge_of.resize(triangles * 3u, k_none);
  for (u32 first = 0; first < sides.size();) {
    u32 end = first + 1u;
    while (end < sides.size() && sides[end].key == sides[first].key)
      ++end;
    ShapeEdges::Edge edge;
    edge.a = static_cast<u32>(sides[first].key >> 32);
    edge.b = static_cast<u32>(sides[first].key & 0xFFFFFFFFull);
    edge.t0 = sides[first].corner / 3u;
    edge.t1 = edge.t0;
    const bool forward = welded_corner(sides[first].corner) == edge.a;
    if (end - first == 2u && (welded_corner(sides[first + 1u].corner) == edge.a) != forward) {
      edge.t1 = sides[first + 1u].corner / 3u;
      // Along the edge as the first triangle runs it, counter-clockwise from outside, the second
      // normal is turned from the first by a positive angle where the surface folds away.
      const P3 ab = out.position[edge.b] - out.position[edge.a];
      const P3 along = normalized(forward ? ab : ab * -1.0);
      const P3 n0 = surface.face_normal[edge.t0];
      const P3 n1 = surface.face_normal[edge.t1];
      edge.turn = angle_of(dot(cross(n0, n1), along), dot(n0, n1));
    } else {
      ++out.not_turning;
    }
    for (u32 s = first; s < end; ++s)
      out.edge_of[sides[s].corner] = out.edges.size();
    out.edges.push_back(edge);
    first = end;
  }
}

void solve_shape_turn(const MeshSurface& surface, const ShapeEdges& edges, f64 radius,
                      std::span<const u32> points, std::span<f64> out) {
  // The point a triangle or an edge was last met for, plus one: cleared once, not once a point.
  Vector<u32> triangle_met(surface.triangle_count(), 0u);
  Vector<u32> edge_met(edges.edges.size(), 0u);
  Vector<u32> walk;
  for (u32 i = 0; i < points.size(); ++i) {
    const u32 stamp = i + 1u;
    const u32 point = points[i];
    const P3 centre = edges.position[point];
    walk.clear();
    for (u32 c = edges.corner_offset[point]; c < edges.corner_offset[point + 1u]; ++c) {
      const u32 t = edges.corners[c] / 3u;
      if (triangle_met[t] == stamp) continue;
      triangle_met[t] = stamp;
      walk.push_back(t);
    }
    f64 sum = 0.0;
    for (u32 at = 0; at < walk.size(); ++at) {
      const u32 t = walk[at];
      for (u32 k = 0; k < 3; ++k) {
        const u32 e = edges.edge_of[t * 3u + k];
        if (e == k_none || edge_met[e] == stamp) continue;
        edge_met[e] = stamp;
        const ShapeEdges::Edge& edge = edges.edges[e];
        const f64 inside =
            length_in_ball(edges.position[edge.a], edges.position[edge.b], centre, radius);
        if (!(inside > 0.0)) continue;
        if (edge.t0 == edge.t1) continue;  // it does not turn: the walk stops, from any triangle
        sum += edge.turn * inside;
        const u32 other = edge.t0 == t ? edge.t1 : edge.t0;
        if (triangle_met[other] == stamp) continue;
        triangle_met[other] = stamp;
        walk.push_back(other);
      }
    }
    out[i] = sum / (2.0 * radius);
  }
}

f64 shape_openness(const MeshSurface& surface, const ShapeEdges& edges, const SurfaceBvh& bvh,
                   std::span<const P3> directions, f64 lift, f64 radius, u32 point) {
  const P3 p = edges.position[point];
  f64 sum = 0.0;
  f64 weight = 0.0;
  for (u32 c = edges.corner_offset[point]; c < edges.corner_offset[point + 1u]; ++c) {
    const u32 t = edges.corners[c] / 3u;
    const u32 k = edges.corners[c] % 3u;
    const P3 a = surface.corner(t, (k + 1u) % 3u) - p;
    const P3 b = surface.corner(t, (k + 2u) % 3u) - p;
    const f64 angle = angle_of(length_of(cross(a, b)), dot(a, b));
    if (!(angle > 0.0) || !(surface.face_area[t] > 0.0)) continue;
    const P3 inward = surface.centroid(t) - p;
    const f64 half_way = 0.5 * length_of(inward);
    const f64 inset = k_inset_share * radius < half_way ? k_inset_share * radius : half_way;
    const P3 n = surface.face_normal[t];
    const P3 origin = p + normalized(inward) * inset + n * lift;
    sum += angle * openness_at(bvh, directions, origin, n, radius);
    weight += angle;
  }
  return weight > 0.0 ? sum / weight : 1.0;
}

bool shape_masks_asked(const ClusterFileData& data) noexcept {
  for (const ClusterFileMaterialShape& shape : data.material_shape) {
    if ((shape.flags & k_material_shape_asks) != 0) return true;
  }
  return false;
}

bool plan_shape_masks(const ClusterFileData& data, ShapeMaskPlan& out, std::string& error) {
  const ClusterMesh& mesh = data.mesh.mesh;
  // The finest level's triangles over every level's vertices: the weld then names a coarser
  // level's copy of a vertex by the point the finest level has there.
  Vector<u32> indices;
  for (u32 c = 0; c < mesh.clusters.size(); ++c) {
    if (c < data.mesh.lod.size() && data.mesh.lod[c].level != 0) continue;
    const ClusterDesc& cluster = mesh.clusters[c];
    for (u32 t = 0; t < cluster.triangle_count; ++t) {
      const u32 packed = mesh.triangles[cluster.triangle_offset + t];
      for (u32 k = 0; k < 3; ++k)
        indices.push_back(cluster.vertex_offset + ClusterMesh::unpack(packed, k));
    }
  }
  if (!make_mesh_surface(std::span<const Vec3>(mesh.vertices.data(), mesh.vertices.size()),
                         std::span<const u32>(indices.data(), indices.size()), "the mesh",
                         out.surface, error))
    return false;
  out.bvh.build(out.surface);
  build_shape_edges(out.surface, out.edges);
  out.lift = openness_lift(out.surface);

  // The distinct asks, and each material's.
  out.asks.clear();
  Vector<u32> ask_of_material(data.material_shape.size(), k_none);
  for (u32 m = 0; m < data.material_shape.size(); ++m) {
    const ClusterFileMaterialShape& shape = data.material_shape[m];
    if ((shape.flags & k_material_shape_asks) == 0) continue;
    const f64 curvature = static_cast<f64>(shape.curvature_radius_m);
    const f64 openness = static_cast<f64>(shape.openness_radius_m);
    u32 found = 0;
    while (found < out.asks.size() &&
           !(out.asks[found].curvature_radius == curvature &&
             out.asks[found].openness_radius == openness && out.asks[found].rays == shape.rays))
      ++found;
    if (found == out.asks.size()) {
      ShapeMaskPlan::Ask ask;
      ask.curvature_radius = curvature;
      ask.openness_radius = openness;
      ask.rays = shape.rays;
      openness_directions(shape.rays, ask.directions);
      out.asks.push_back(std::move(ask));
    }
    ask_of_material[m] = found;
  }

  // The point each welded vertex is solved at: itself where the finest level has it, and for a
  // vertex only a coarser level has, the nearest corner of the nearest finest triangle.
  const f64 reach = length_of(out.surface.hi - out.surface.lo) + 1.0;
  Vector<u32> solved_at(out.surface.welded, k_none);
  const auto point_of = [&](u32 welded) {
    if (solved_at[welded] != k_none) return solved_at[welded];
    u32 point = welded;
    if (out.edges.corner_offset[welded] == out.edges.corner_offset[welded + 1u]) {
      const P3 p = out.edges.position[welded];
      SurfaceHit hit;
      if (out.bvh.closest(p, reach, {}, hit)) {
        f64 best = 0.0;
        for (u32 k = 0; k < 3; ++k) {
          const P3 d = out.surface.corner(hit.triangle, k) - p;
          const f64 d2 = dot(d, d);
          if (k != 0 && !(d2 < best)) continue;
          best = d2;
          point = out.surface.weld[out.surface.indices[hit.triangle * 3u + k]];
        }
      }
    }
    solved_at[welded] = point;
    return point;
  };

  constexpr u64 k_not_asked = ~0ull;
  Vector<u64> wanted(mesh.vertices.size(), k_not_asked);
  for (u32 c = 0; c < mesh.clusters.size(); ++c) {
    const u32 material = c < data.cluster_material.size() ? data.cluster_material[c] : 0u;
    const u32 ask = material < ask_of_material.size() ? ask_of_material[material] : k_none;
    if (ask == k_none) continue;
    const ClusterDesc& cluster = mesh.clusters[c];
    for (u32 i = 0; i < cluster.vertex_count; ++i) {
      const u32 v = cluster.vertex_offset + i;
      wanted[v] = (static_cast<u64>(ask) << 32) | point_of(out.surface.weld[v]);
    }
  }
  out.points.clear();
  for (const u64 point : wanted) {
    if (point != k_not_asked) out.points.push_back(point);
  }
  std::sort(out.points.begin(), out.points.end());
  out.points.resize(static_cast<u32>(std::unique(out.points.begin(), out.points.end()) -
                                     out.points.begin()));
  out.vertex_point.clear();
  out.vertex_point.resize(wanted.size(), k_none);
  for (u32 v = 0; v < wanted.size(); ++v) {
    if (wanted[v] == k_not_asked) continue;
    out.vertex_point[v] = static_cast<u32>(
        std::lower_bound(out.points.begin(), out.points.end(), wanted[v]) - out.points.begin());
  }
  return true;
}

void solve_shape_masks(const ShapeMaskPlan& plan, u32 first, std::span<u32> words) {
  const u32 count = static_cast<u32>(words.size());
  Vector<u32> points;
  Vector<f64> turns;
  for (u32 begin = 0; begin < count;) {
    // The points of one ask are together, so a run of them shares its radii.
    const u32 ask_index = static_cast<u32>(plan.points[first + begin] >> 32);
    points.clear();
    u32 end = begin;
    while (end < count && static_cast<u32>(plan.points[first + end] >> 32) == ask_index) {
      points.push_back(static_cast<u32>(plan.points[first + end] & 0xFFFFFFFFull));
      ++end;
    }
    const ShapeMaskPlan::Ask& ask = plan.asks[ask_index];
    turns.clear();
    turns.resize(points.size(), 0.0);
    solve_shape_turn(plan.surface, plan.edges, ask.curvature_radius,
                     std::span<const u32>(points.data(), points.size()),
                     std::span<f64>(turns.data(), turns.size()));
    const std::span<const P3> directions(ask.directions.data(), ask.directions.size());
    for (u32 i = 0; i < points.size(); ++i) {
      const f64 share = turns[i] / k_pi;
      ShapeMask mask;
      mask.convexity = static_cast<f32>(share > 0.0 ? share : 0.0);
      mask.concavity = static_cast<f32>(share < 0.0 ? -share : 0.0);
      mask.openness =
          static_cast<f32>(shape_openness(plan.surface, plan.edges, plan.bvh, directions, plan.lift,
                                          ask.openness_radius, points[i]));
      words[begin + i] = pack_shape_mask(mask);
    }
    begin = end;
  }
}

void gather_shape_masks(const ShapeMaskPlan& plan, std::span<const u32> words, Vector<u32>& out) {
  out.clear();
  out.resize(plan.vertex_point.size(), k_shape_mask_neutral);
  for (u32 v = 0; v < plan.vertex_point.size(); ++v) {
    if (plan.vertex_point[v] != k_none) out[v] = words[plan.vertex_point[v]];
  }
}

u64 shape_mask_key(u64 container_hash) noexcept {
  return hash_combine(hash_combine(u64{0x53484150454d534bull}, container_hash),  // "SHAPEMSK"
                      u64{k_shape_mask_version});
}

std::string shape_mask_path(std::string_view ddc_root, u64 key) {
  constexpr char k_digits[] = "0123456789abcdef";
  std::string name;
  for (u32 i = 0; i < 16; ++i)
    name += k_digits[(key >> ((15u - i) * 4u)) & 0xfull];
  return io::join_path(io::join_path(ddc_root, "shape"), name + ".shape");
}

bool write_shape_masks(std::string_view path, u64 container_hash, std::span<const u32> masks,
                       std::string* error) {
  ShapeMaskFileHeader header;
  header.version = k_shape_mask_version;
  header.key = shape_mask_key(container_hash);
  header.container_hash = container_hash;
  header.content_hash = hash_bytes(masks.data(), masks.size_bytes());
  header.vertex_count = static_cast<u32>(masks.size());
  std::string bytes(sizeof(header) + masks.size_bytes(), '\0');
  std::memcpy(bytes.data(), &header, sizeof(header));
  if (!masks.empty()) std::memcpy(bytes.data() + sizeof(header), masks.data(), masks.size_bytes());
  const io::Status status = io::publish_file(path, bytes);
  if (status != io::Status::Ok) {
    return fail(error, "cannot write shape masks '" + std::string(path) +
                           "': " + io::status_name(status));
  }
  return true;
}

bool read_shape_masks(std::string_view path, u64 container_hash, Vector<u32>& out,
                      std::string* error) {
  out.clear();
  const std::string label = "shape masks '" + std::string(path) + "' ";
  std::string bytes;
  const io::Status status = io::read_file(path, bytes);
  if (status != io::Status::Ok) return fail(error, label + "unread: " + io::status_name(status));
  ShapeMaskFileHeader header;
  const ShapeMaskFileHeader expected;
  if (bytes.size() < sizeof(header)) return fail(error, label + "is shorter than its header");
  std::memcpy(static_cast<void*>(&header), bytes.data(), sizeof(header));
  if (std::memcmp(header.magic, expected.magic, sizeof(header.magic)) != 0)
    return fail(error, label + "is not a shape mask file");
  if (header.version != k_shape_mask_version)
    return fail(error, label + "is version " + std::to_string(header.version));
  if (header.container_hash != container_hash || header.key != shape_mask_key(container_hash))
    return fail(error, label + "answers another container");
  const u64 payload = bytes.size() - sizeof(header);
  if (payload != u64{header.vertex_count} * sizeof(u32))
    return fail(error, label + "holds " + std::to_string(payload) + " bytes for " +
                           std::to_string(header.vertex_count) + " vertices");
  if (hash_bytes(bytes.data() + sizeof(header), static_cast<usize>(payload)) !=
      header.content_hash)
    return fail(error, label + "does not hold the bytes its header hashed");
  out.resize(header.vertex_count);
  if (payload != 0)
    std::memcpy(out.data(), bytes.data() + sizeof(header), static_cast<usize>(payload));
  return true;
}

}  // namespace engine::geometry
