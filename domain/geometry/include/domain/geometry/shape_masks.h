#pragma once

// **Masks from a mesh's own shape** (roadmap G335; docs/subsystems/geometry.md, "Shape masks"):
// for every vertex of a cluster container how convex the surface is there, how hollow, and how
// open to the sky, so wear, dirt or snow can be placed on any mesh, imported or generated, without
// a painter. A derived node of its own beside the container, `<ddc>/shape/<key>.shape`, solved only
// for a container whose materials ask for it (`ClusterFileMaterialShape`, cluster_file.h).
//
// The three, in the mesh's own space and metres, with r the curvature radius and R the openness
// radius the material asks for:
//
//   turn       T(v) = sum over the edges e of the surface joined to v inside the ball B(v, r) of
//              beta(e) * |e in B(v, r)| / (2 r), radians: beta is the edge's signed dihedral turn,
//              positive where the surface folds away from its outside (a convex edge). An edge
//              between two coplanar triangles turns by nothing, so the triangulation of a flat
//              face does not reach the answer.
//   convexity  clamp(T / pi, 0, 1)      concavity  clamp(-T / pi, 0, 1)
//   openness   the cosine-weighted share of the hemisphere that nothing hides within R
//              (`openness_at`, mesh_surface.h: the cover's term), averaged over the triangles at v
//              by their corner angles, with no ground under the mesh
//
// **Deterministic**: f64 with IEEE `+ - * /` and `sqrt`, `portable_atan2`, the deterministic sines
// and total orders; each point is solved from the mesh alone and written to its own slot, so the
// same bytes come from every toolchain and however the points are divided between threads.

#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/geometry/cluster_file.h>
#include <domain/geometry/mesh_surface.h>

#include <span>
#include <string>
#include <string_view>

namespace engine::geometry {

// ---- one point's masks -------------------------------------------------------------------------

// The word a vertex carries: convexity in bits 0..7, concavity in 8..15, openness in 16..23, each
// value * 255 rounded to nearest, and zero above.
struct ShapeMask {
  f32 convexity = 0.0f;
  f32 concavity = 0.0f;
  f32 openness = 1.0f;
};
u32 pack_shape_mask(const ShapeMask& mask) noexcept;
ShapeMask unpack_shape_mask(u32 word) noexcept;
// Flat and open: what a vertex of a material that does not ask holds.
inline constexpr u32 k_shape_mask_neutral = 0x00FF0000u;

// ---- the solve over a surface ------------------------------------------------------------------

// The welded edges of a surface and the turn at each. An edge two triangles share with opposite
// windings turns; every other kind (a border, an edge of three triangles or more, two triangles
// wound the same way) turns by nothing, stops the walk of the surface joined to a point, and is
// counted. A triangle with no area, or with two corners in one place, has no edges here.
struct ShapeEdges {
  struct Edge {
    u32 a = 0;  // welded vertices, a < b
    u32 b = 0;
    u32 t0 = 0;
    u32 t1 = 0;      // `t0` when the edge does not turn
    f64 turn = 0.0;  // radians, -pi to pi; positive is convex
  };
  Vector<Edge> edges;         // ascending by (a, b)
  Vector<u32> edge_of;        // per triangle corner k: the edge from corner k to k + 1, or ~0
  Vector<u32> corner_offset;  // CSR over welded vertices, `welded + 1` offsets
  Vector<u32> corners;        // triangle * 3 + k, ascending within a vertex
  Vector<P3> position;        // per welded vertex; ascending, as the weld numbers them
  u32 not_turning = 0;        // edges of the other kinds
};
void build_shape_edges(const MeshSurface& surface, ShapeEdges& out);

// T(v) at each of `points` (welded vertices), radians, into the same slot of `out`. It allocates
// scratch the size of the mesh once a call, so a caller hands it long runs.
void solve_shape_turn(const MeshSurface& surface, const ShapeEdges& edges, f64 radius,
                      std::span<const u32> points, std::span<f64> out);

// The mean openness at one welded vertex, over `directions` (`openness_directions`).
f64 shape_openness(const MeshSurface& surface, const ShapeEdges& edges, const SurfaceBvh& bvh,
                   std::span<const P3> directions, f64 lift, f64 radius, u32 point);

// ---- a container's masks ------------------------------------------------------------------------

// What a container asks for, laid out as work: every distinct (ask, point) once, whatever number of
// clusters and levels carry the vertex. The surface is the finest level's, whole, so a part that
// does not ask still shelters one that does. Built in place and never moved: the BVH points into
// the surface beside it.
struct ShapeMaskPlan {
  ShapeMaskPlan() = default;
  ENGINE_NON_COPYABLE(ShapeMaskPlan);

  MeshSurface surface;
  SurfaceBvh bvh;
  ShapeEdges edges;
  f64 lift = 0.0;
  struct Ask {
    f64 curvature_radius = 0.0;
    f64 openness_radius = 0.0;
    u32 rays = 0;
    Vector<P3> directions;
  };
  Vector<Ask> asks;          // distinct, in the materials' order
  Vector<u64> points;        // ask << 32 | welded vertex, ascending
  Vector<u32> vertex_point;  // per container vertex: into `points`, or ~0 for one not asked for
};

// Whether any material of `data` asks.
bool shape_masks_asked(const ClusterFileData& data) noexcept;

// False, with a sentence, for a container that asks and has no finest triangles to solve on.
bool plan_shape_masks(const ClusterFileData& data, ShapeMaskPlan& out, std::string& error);

// Solves points [first, first + words.size()) of the plan. Any division of the points gives the
// same words, so a host spreads them over its workers in as many runs as it likes.
void solve_shape_masks(const ShapeMaskPlan& plan, u32 first, std::span<u32> words);

// One word per container vertex, parallel to `ClusterMesh::vertices` and so in the order of the
// container's pages: a page's masks are one contiguous run, as its vertices are.
void gather_shape_masks(const ShapeMaskPlan& plan, std::span<const u32> words, Vector<u32>& out);

// ---- the derived node --------------------------------------------------------------------------

// Moves with any change that makes a file already written wrong: the masks' definitions, the
// openness's directions, the word's packing. In the key, so an old file is simply not found.
inline constexpr u32 k_shape_mask_version = G335_SHAPE_MASK_VERSION_OWED;

// The key of a container's masks: its content hash, which covers the mesh **and** the materials'
// asks with their radii and rays, and the version above. The container's own key does not know the
// masks exist.
u64 shape_mask_key(u64 container_hash) noexcept;
// `<ddc_root>/shape/<key as 16 lower-case hex digits>.shape`.
std::string shape_mask_path(std::string_view ddc_root, u64 key);

// The file: this header, then `vertex_count` words. Little-endian, 40 bytes and 4 a vertex.
struct ShapeMaskFileHeader {
  char magic[4] = {'S', 'H', 'P', 'M'};
  u32 version = 0;
  u64 key = 0;
  u64 container_hash = 0;
  u64 content_hash = 0;  // of every byte after the header
  u32 vertex_count = 0;
  u32 reserved = 0;
};
static_assert(sizeof(ShapeMaskFileHeader) == 40, "the shape mask file header is 40 bytes");

bool write_shape_masks(std::string_view path, u64 container_hash, std::span<const u32> masks,
                       std::string* error = nullptr);
// Refuses, with a sentence and `out` empty, a file that is not one, is another version's, answers
// another container or whose bytes are not the ones its header hashed.
bool read_shape_masks(std::string_view path, u64 container_hash, Vector<u32>& out,
                      std::string* error = nullptr);

}  // namespace engine::geometry
