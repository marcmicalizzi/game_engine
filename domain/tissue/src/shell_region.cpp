// A shell region from a patch of surface (domain/tissue/shell_region.h; docs/subsystems/tissue.md,
// "A shell region from a patch of surface").

#include "mesh_query.h"

#include <core/containers/vector.h>
#include <domain/tissue/shell_region.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <utility>

namespace engine::tissue {

namespace {

using query::D3;
using query::d3;

// How far from 1 a normal's length may be. A normal scales the thickness it carries, so this is the
// thickness's relative error: an f32 or a 16-bit snorm unit vector is well inside it, and an
// unnormalized one is not.
constexpr f64 k_unit_tolerance = 1.0e-4;

// How far a node may be from where exact arithmetic puts it, over its prism's largest coordinate C.
// An f32 rounds a coordinate by at most 2^-24 of itself, and an inner node carries three roundings:
// its own and its outer twin's, 2^-24 C each, and its normal's, 2^-24 of the offset normal *
// thickness, which joins two nodes of the prism and so is at most 2 C along an axis. That is
// 4 2^-24 C along each axis and 4 sqrt(3) 2^-24 C = 6.9 2^-24 C in all: under 2^-21 C. The normal's
// share is an f32's rounding of the normal as it was given: one that came from 16 bits is the
// caller's datum, and what those 16 bits lost is not counted here.
constexpr f64 k_position_error = 1.0 / 2097152.0;

std::string str(u64 v) { return std::to_string(v); }

std::string num(f64 v) {
  char buffer[48];
  std::snprintf(buffer, sizeof(buffer), "%.6g", v);
  return buffer;
}

bool finite(const Vec3& v) {
  return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

// These two take their points by reference because each is called more than once in one expression:
// an aggregate passed by value there is the shape one release compiler gets wrong
// (docs/experiments/msvc-ob2-avx2-miscompile.md), and a wrong floor would look like a floor.
f64 largest_coordinate(const D3& v) {
  return std::max({std::fabs(v.x), std::fabs(v.y), std::fabs(v.z)});
}

f64 area(const D3& a, const D3& b, const D3& c) {
  return 0.5 * query::length(query::cross(b - a, c - a));
}

// The largest volume a cell could show by the rounding of its nodes alone, `reach` its prism's
// largest coordinate (a cell need not hold the outer twin whose rounding its inner node carries):
// to first order a tetrahedron's volume changes by a third of a face's area for each unit its
// opposite corner moves. A cell no larger than this has no sign the data can vouch for, and is
// refused as "nothing".
f64 volume_noise(const D3 x[4], f64 reach) {
  const f64 faces = area(x[1], x[2], x[3]) + area(x[0], x[2], x[3]) + area(x[0], x[1], x[3]) +
                    area(x[0], x[1], x[2]);
  return faces / 3.0 * reach * k_position_error;
}

struct Refuse {
  ShellRefusal* out;
  bool operator()(ShellRefusalKind kind, std::string sentence, u32 element = 0, u32 other = 0,
                  f64 value = 0.0) const {
    if (out != nullptr) *out = ShellRefusal{kind, element, other, value, std::move(sentence)};
    return false;
  }
};

// Union-find with the lower index as the root, so the answer does not depend on the order.
struct Sets {
  Vector<u32> parent;
  explicit Sets(u32 n) : parent(n) {
    for (u32 i = 0; i < n; ++i)
      parent[i] = i;
  }
  u32 find(u32 i) {
    while (parent[i] != i) {
      parent[i] = parent[parent[i]];
      i = parent[i];
    }
    return i;
  }
  void join(u32 a, u32 b) {
    a = find(a);
    b = find(b);
    parent[std::max(a, b)] = std::min(a, b);
  }
};

// One triangle's use of an edge.
struct EdgeUse {
  u64 key;     // (low vertex << 32) | high vertex
  u32 corner;  // the triangle corner the edge leaves from: 3 * triangle + k
};

bool check_options(const ShellRegionOptions& o, const Refuse& refuse) {
  using K = ShellRefusalKind;
  if (o.name.empty()) return refuse(K::Name, "the region has no name");
  if (!(o.thickness_m > 0.0) || !std::isfinite(o.thickness_m))
    return refuse(K::Thickness,
                  "the thickness is " + num(o.thickness_m) +
                      " m: the caller names a positive one, there is no default",
                  0, 0, o.thickness_m);
  const Material& m = o.material;
  const auto positive = [](f64 v) { return v > 0.0 && std::isfinite(v); };
  if (!positive(m.bulk_modulus_pa) || !positive(m.shear_modulus_pa) || !positive(m.density_kg_m3))
    return refuse(K::Material, "material '" + m.name +
                                   "' has a modulus or density that is not positive: the caller "
                                   "names them, there is no default");
  if (!(m.bulk_modulus_pa > 5.0 * m.shear_modulus_pa / 3.0))
    return refuse(K::Material, "material '" + m.name +
                                   "' has K <= 5 mu / 3, which the solver's law (bulk-edge-v0) "
                                   "cannot represent");
  if (o.anchor_kind == TargetKind::Bone) {
    if (o.anchor.empty()) return refuse(K::Anchor, "the inner face is tied to a bone with no name");
  } else if (o.anchor_kind == TargetKind::World) {
    if (!o.anchor.empty())
      return refuse(K::Anchor, "the inner face is tied to the world, which takes no name, and '" +
                                   o.anchor + "' is given");
  } else {
    return refuse(K::Anchor, "the inner face is tied to a bone or the world, nothing else");
  }
  return true;
}

// Whether the patch is one connected manifold sheet with one boundary loop, wound one way, its
// normals out of its faces.
bool check_patch(const ShellPatch& p, const Refuse& refuse) {
  using K = ShellRefusalKind;
  // A block's bytes are counted in 32 bits: 24 a vertex for the nodes, 48 a triangle for the cells.
  // No case reaches the refusal that holds a patch to it at a sane size: the smallest
  // patch past it is over a gigabyte.
  constexpr usize k_most_vertices = 0xffffffffu / 24;
  constexpr usize k_most_indices = 0xffffffffu / 48 * 3;
  if (p.positions.empty() || p.triangles.empty() || p.triangles.size() % 3 != 0 ||
      p.normals.size() != p.positions.size())
    return refuse(K::PatchArrays, "the patch has " + str(p.positions.size()) + " positions, " +
                                      str(p.normals.size()) + " normals and " +
                                      str(p.triangles.size()) +
                                      " triangle indices: it needs a normal a position and three "
                                      "indices a triangle");
  if (p.positions.size() > k_most_vertices || p.triangles.size() > k_most_indices)
    return refuse(K::PatchArrays, "the patch has " + str(p.positions.size()) + " positions and " +
                                      str(p.triangles.size()) +
                                      " triangle indices: a block's bytes are counted in 32 bits, "
                                      "which hold a region of at most " +
                                      str(k_most_vertices) + " positions and " +
                                      str(k_most_indices) + " indices");
  const u32 n = static_cast<u32>(p.positions.size());
  const u32 corners = static_cast<u32>(p.triangles.size());
  for (u32 i = 0; i < n; ++i) {
    if (!finite(p.positions[i]) || !finite(p.normals[i]))
      return refuse(K::NotFinite, "vertex " + str(i) + "'s position or normal is not finite", i);
    const f64 length = query::length(d3(p.normals[i]));
    if (std::fabs(length - 1.0) > k_unit_tolerance)
      return refuse(K::NormalNotUnit,
                    "vertex " + str(i) + "'s normal has length " + num(length) + ", not 1", i, 0,
                    length);
  }
  for (u32 c = 0; c < corners; ++c)
    if (p.triangles[c] >= n)
      return refuse(
          K::IndexOutOfRange,
          "triangle " + str(c / 3) + " names vertex " + str(p.triangles[c]) + " of " + str(n),
          c / 3, p.triangles[c]);
  for (u32 c = 0; c < corners; c += 3) {
    const u32* v = p.triangles.data() + c;
    // A repeated vertex has no area either.
    if (!(area(d3(p.positions[v[0]]), d3(p.positions[v[1]]), d3(p.positions[v[2]])) > 0.0))
      return refuse(K::DegenerateTriangle, "triangle " + str(c / 3) + " has no area", c / 3);
  }

  // ---- the edges: used once (the boundary) or twice in opposite directions
  Vector<EdgeUse> uses(corners);
  const auto next = [](u32 c) { return c % 3 == 2 ? c - 2 : c + 1; };
  for (u32 c = 0; c < corners; ++c) {
    const u32 a = p.triangles[c];
    const u32 b = p.triangles[next(c)];
    uses[c] = EdgeUse{(static_cast<u64>(std::min(a, b)) << 32) | std::max(a, b), c};
  }
  std::sort(uses.begin(), uses.end(), [](const EdgeUse& x, const EdgeUse& y) {
    return x.key != y.key ? x.key < y.key : x.corner < y.corner;
  });
  Sets joined(n);      // vertices, by the edges between them
  Sets fans(corners);  // the corners at a vertex, by the edges they share there
  constexpr u32 k_none = 0xffffffffu;
  Vector<u32> boundary_next(n, k_none);
  u32 boundary_edges = 0;
  for (u32 i = 0; i < corners;) {
    u32 j = i;
    while (j < corners && uses[j].key == uses[i].key)
      ++j;
    const u32 low = static_cast<u32>(uses[i].key >> 32);
    const u32 high = static_cast<u32>(uses[i].key & 0xffffffffu);
    const std::string edge = "edge (" + str(low) + ", " + str(high) + ")";
    if (j - i > 2)
      return refuse(K::NonManifoldEdge, edge + " has " + str(j - i) + " triangles, not one or two",
                    low, high, static_cast<f64>(j - i));
    joined.join(low, high);
    const u32 c0 = uses[i].corner;
    if (j - i == 2) {
      const u32 c1 = uses[i + 1].corner;
      if (p.triangles[c0] == p.triangles[c1])
        return refuse(K::WindingConflict,
                      edge + " is run the same way by triangles " + str(c0 / 3) + " and " +
                          str(c1 / 3) + ": the patch is not wound one way",
                      low, high);
      fans.join(c0, next(c1));
      fans.join(next(c0), c1);
    }
    i = j;
  }
  // ---- the vertices: each one fan of triangles
  Vector<u32> fan_of(n, k_none);
  for (u32 c = 0; c < corners; ++c) {
    const u32 v = p.triangles[c];
    const u32 fan = fans.find(c);
    if (fan_of[v] == k_none) fan_of[v] = fan;
    if (fan_of[v] != fan)
      return refuse(K::NonManifoldVertex,
                    "vertex " + str(v) + " joins two fans of triangles that share no edge there",
                    v);
  }
  for (u32 v = 0; v < n; ++v)
    if (fan_of[v] == k_none)
      return refuse(K::UnusedVertex, "vertex " + str(v) + " is in no triangle", v);
  for (u32 v = 0; v < n; ++v)
    if (joined.find(v) != 0)
      return refuse(K::Disconnected,
                    "vertex " + str(v) + " is not joined to vertex 0: the patch is in pieces", v);
  // ---- the boundary: one loop. One fan a vertex, so each has at most one boundary edge out.
  for (u32 i = 0; i < corners; ++i) {
    const bool shared = (i > 0 && uses[i - 1].key == uses[i].key) ||
                        (i + 1 < corners && uses[i + 1].key == uses[i].key);
    if (shared) continue;
    boundary_next[p.triangles[uses[i].corner]] = p.triangles[next(uses[i].corner)];
    ++boundary_edges;
  }
  if (boundary_edges == 0)
    return refuse(K::Closed, "the patch is a closed surface: a patch has a boundary");
  u32 loops = 0;
  u32 second = 0;
  for (u32 v = 0; v < n; ++v) {
    if (boundary_next[v] == k_none) continue;
    if (++loops == 2) second = v;
    for (u32 at = v; boundary_next[at] != k_none;)
      at = std::exchange(boundary_next[at], k_none);
  }
  if (loops > 1)
    return refuse(K::Hole,
                  "the patch has a hole: " + str(loops) +
                      " boundary loops, the second through "
                      "vertex " +
                      str(second),
                  second, 0, static_cast<f64>(loops));

  for (u32 c = 0; c < corners; ++c) {
    const u32* t = p.triangles.data() + c / 3 * 3;
    const D3 a = d3(p.positions[t[0]]);
    const D3 face = query::cross(d3(p.positions[t[1]]) - a, d3(p.positions[t[2]]) - a);
    const u32 v = p.triangles[c];
    if (!(query::dot(face, d3(p.normals[v])) > 0.0))
      return refuse(K::NormalAgainstFace,
                    "vertex " + str(v) + "'s normal does not point out of triangle " + str(c / 3) +
                        "'s front",
                    v, c / 3);
  }
  return true;
}

}  // namespace

const char* shell_refusal_name(ShellRefusalKind kind) noexcept {
  switch (kind) {
    case ShellRefusalKind::None: return "none";
    case ShellRefusalKind::Name: return "name";
    case ShellRefusalKind::Thickness: return "thickness";
    case ShellRefusalKind::Material: return "material";
    case ShellRefusalKind::Anchor: return "anchor";
    case ShellRefusalKind::PatchArrays: return "patch-arrays";
    case ShellRefusalKind::NotFinite: return "not-finite";
    case ShellRefusalKind::NormalNotUnit: return "normal-not-unit";
    case ShellRefusalKind::IndexOutOfRange: return "index-out-of-range";
    case ShellRefusalKind::DegenerateTriangle: return "degenerate-triangle";
    case ShellRefusalKind::NonManifoldEdge: return "non-manifold-edge";
    case ShellRefusalKind::WindingConflict: return "winding-conflict";
    case ShellRefusalKind::NonManifoldVertex: return "non-manifold-vertex";
    case ShellRefusalKind::UnusedVertex: return "unused-vertex";
    case ShellRefusalKind::Disconnected: return "disconnected";
    case ShellRefusalKind::Closed: return "closed";
    case ShellRefusalKind::Hole: return "hole";
    case ShellRefusalKind::NormalAgainstFace: return "normal-against-face";
    case ShellRefusalKind::InvertedCell: return "inverted-cell";
  }
  return "unknown";
}

bool build_shell_region(const ShellPatch& patch, const ShellRegionOptions& options, TissueFile& out,
                        ShellRefusal* refusal) {
  out = TissueFile{};
  if (refusal != nullptr) *refusal = ShellRefusal{};
  const Refuse refuse{refusal};
  if (!check_options(options, refuse) || !check_patch(patch, refuse)) return false;
  const u32 n = static_cast<u32>(patch.positions.size());
  const u32 triangles = static_cast<u32>(patch.triangles.size() / 3);

  // ---- the nodes: the patch's vertices, then their inner twins
  Vector<Vec3> nodes(2 * n);
  for (u32 i = 0; i < n; ++i) {
    nodes[i] = patch.positions[i];
    const D3 inner = d3(patch.positions[i]) - d3(patch.normals[i]) * options.thickness_m;
    // Before the cast, which is undefined for a value past an f32's range.
    if (!(largest_coordinate(inner) <= static_cast<f64>(std::numeric_limits<f32>::max())))
      return refuse(ShellRefusalKind::NotFinite,
                    "vertex " + str(i) + "'s inner twin is not finite as an f32: a thickness of " +
                        num(options.thickness_m) + " m puts it out of range",
                    i);
    nodes[n + i] =
        Vec3{static_cast<f32>(inner.x), static_cast<f32>(inner.y), static_cast<f32>(inner.z)};
  }

  // ---- the cells: each prism in three, by the header's rule
  Vector<u32> cells(12 * triangles);
  for (u32 t = 0; t < triangles; ++t) {
    u32 v[3] = {patch.triangles[3 * t], patch.triangles[3 * t + 1], patch.triangles[3 * t + 2]};
    // Sorting the corners by an odd permutation turns the triangle over, and its cells with it.
    bool odd = false;
    const auto order = [&](u32 a, u32 b) {
      if (v[a] <= v[b]) return;
      std::swap(v[a], v[b]);
      odd = !odd;
    };
    order(0, 1);
    order(1, 2);
    order(0, 1);
    const u32 l = v[0];
    const u32 m = v[1];
    const u32 h = v[2];
    f64 reach = 0.0;
    for (const u32 corner : v)
      reach = std::max({reach, largest_coordinate(d3(nodes[corner])),
                        largest_coordinate(d3(nodes[n + corner]))});
    // Written positive for corners l, m, h counter-clockwise seen from outside.
    u32 cell[3][4] = {{l, m, n + h, h}, {l, m, n + m, n + h}, {l, n + l, n + h, n + m}};
    for (u32 k = 0; k < 3; ++k) {
      u32* c = cell[k];
      if (odd) std::swap(c[2], c[3]);
      const D3 x[4] = {d3(nodes[c[0]]), d3(nodes[c[1]]), d3(nodes[c[2]]), d3(nodes[c[3]])};
      const f64 volume = query::tet_volume(x[0], x[1], x[2], x[3]);
      const u32 index = 3 * t + k;
      const f64 noise = volume_noise(x, reach);
      if (!(volume > noise)) {
        const std::string thickness = "a thickness of " + num(options.thickness_m) + " m ";
        // Inside the noise the sign says nothing, so the sentence does not claim a fold.
        return refuse(ShellRefusalKind::InvertedCell,
                      "cell " + str(index) + " of triangle " + str(t) + " has volume " +
                          num(volume) + " m^3: " + thickness +
                          (volume < -noise
                               ? "folds the inner face there"
                               : "leaves a cell its f32 positions cannot tell from nothing, folded "
                                 "flat or too thin"),
                      index, t, volume);
      }
      std::copy(c, c + 4, cells.data() + 4 * index);
    }
  }

  // ---- the definition
  TissueDefinition& d = out.definition;
  d.format = k_tissue_format;
  d.name = options.name;
  d.description = "one layer of tetrahedra under a patch of surface";
  d.provenance = "domain/tissue build_shell_region";
  const std::string prefix = options.name + ".";
  add_block(out, prefix + "nodes", BlockKind::RegionNodes,
            std::span<const Vec3>(nodes.data(), nodes.size()));
  add_block(out, prefix + "cells", BlockKind::Tetrahedra,
            std::span<const u32>(cells.data(), cells.size()), 4);
  Vector<u32> set(n);
  for (u32 i = 0; i < n; ++i)
    set[i] = i;
  add_block(out, prefix + k_shell_outer_set, BlockKind::NodeSet,
            std::span<const u32>(set.data(), set.size()));
  for (u32 i = 0; i < n; ++i)
    set[i] = n + i;
  add_block(out, prefix + k_shell_inner_set, BlockKind::NodeSet,
            std::span<const u32>(set.data(), set.size()));

  Region region;
  region.name = options.name;
  region.nodes = prefix + "nodes";
  region.tetrahedra = prefix + "cells";
  region.hero = options.hero;
  MaterialPhase phase;
  phase.material = options.material;
  region.phases.push_back(std::move(phase));
  region.node_sets.push_back(
      NodeSetRef{k_shell_outer_set, prefix + k_shell_outer_set, "the patch's own vertices"});
  region.node_sets.push_back(
      NodeSetRef{k_shell_inner_set, prefix + k_shell_inner_set, "their inner twins, held"});
  d.regions.push_back(std::move(region));

  Attachment held;
  held.name = k_shell_attachment;
  held.region = options.name;
  held.nodes = k_shell_inner_set;
  held.kind = AttachmentKind::Fixed;
  held.target_kind = options.anchor_kind;
  held.target = options.anchor;
  d.attachments.push_back(std::move(held));
  return true;
}

}  // namespace engine::tissue
