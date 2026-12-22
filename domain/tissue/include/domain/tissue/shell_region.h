#pragma once

// A shell region from a patch of surface (docs/subsystems/tissue.md, "A shell region from a patch
// of surface"; roadmap C58): a patch extruded inward to one layer of prisms, each split into three
// tetrahedra, tied at its inner face to one bone — a `Runtime` region of four-node cells, the type
// `build_soft_body` (soft_body.h) and the validators read, and the smallest one that puts the
// solver under a patch of skin without any anatomy's volumes.
//
// **The nodes.** Patch vertex i is node i, at the patch's own position bit for bit; its inner twin
// is node n + i, at `position - normal * thickness`. Triangle t's prism is cells 3t, 3t + 1 and
// 3t + 2.
//
// **The diagonal rule.** A prism's side is a quad over one patch edge, and it is split by the
// diagonal from the *outer* node of the edge's lower-numbered vertex to the *inner* node of its
// higher-numbered one. The rule reads the edge's two vertex numbers and nothing of the prism, so
// the two prisms that share a side split it alike and the mesh has no crack. And it always leaves a
// prism that three tetrahedra fill: of the eight ways to choose three diagonals, the two that do
// not are the cyclic ones, where the diagonals chase each other round the prism (each outer corner
// starts one and each inner corner ends one); under this rule the lowest-numbered corner's outer
// node starts two diagonals and the highest-numbered one's starts none, so no cycle can occur. With
// the corners in rising order l < m < h, outer A and inner B, the cells are
// (A_l, A_m, A_h, B_h), (A_l, A_m, B_m, B_h) and (A_l, B_l, B_m, B_h).
//
// **There is no default thickness**, nor a default stiffness: each stands for something real, and
// the module has no source for one. A zero is refused.
//
// **Refused, never repaired**: `ShellRefusal` names what was wrong and where. One cell is checked
// at a time, so an inner face that folds through itself *locally* — a thickness past the radius of
// curvature — is refused; two far parts of a patch whose inner faces meet across a gap are not
// looked for (roadmap C73). Vertices are joined by number, never by position, so a patch is welded
// before it comes here; and a patch that overlaps itself is not looked for either.
//
// Content-build code: single-threaded, no C-library call but the square root, the output a function
// of the input and its order alone, the same bytes on every toolchain.

#include <core/base/types.h>
#include <core/math/math.h>
#include <domain/tissue/tissue_file.h>

#include <span>
#include <string>

namespace engine::tissue {

// The names the region's parts carry.
inline constexpr const char* k_shell_outer_set = "outer";
inline constexpr const char* k_shell_inner_set = "inner";
inline constexpr const char* k_shell_attachment = "inner-face";

// The patch, all the caller's: one connected sheet with one boundary loop, in metres.
struct ShellPatch {
  std::span<const Vec3> positions;
  std::span<const u32> triangles;  // three a triangle, counter-clockwise seen from outside
  std::span<const Vec3> normals;   // one a vertex, unit, pointing outward
};

struct ShellRegionOptions {
  std::string name = "shell";  // the region's, and its blocks' prefix
  f64 thickness_m = 0.0;       // required: how far the inner face lies along -normal
  Material material;           // required: one phase over the whole shell
  // What the inner face is held to, as data: a `Bone`, by the skeleton's name for it, or the
  // `World`, which takes no name.
  TargetKind anchor_kind = TargetKind::Bone;
  std::string anchor;
  // ADR-0029's hero volume. A size past the budget is the validator's to report
  // (`region.cage_size`), not a refusal here.
  bool hero = false;
};

enum class ShellRefusalKind : u8 {
  None,
  Name,                // an empty region name
  Thickness,           // not a positive finite number
  Material,            // a modulus or density not positive, or K <= 5 mu / 3 (bulk-edge-v0)
  Anchor,              // a bone with no name, the world with one, or another kind of target
  PatchArrays,         // empty, not three indices a triangle, a normal count that differs, too big
  NotFinite,           // element: the vertex, or the one whose inner twin is past an f32's range
  NormalNotUnit,       // element: the vertex; value: the normal's length
  IndexOutOfRange,     // element: the triangle; other: the index
  DegenerateTriangle,  // element: the triangle
  NonManifoldEdge,     // element, other: the edge's vertices; value: its triangles
  WindingConflict,     // element, other: the edge's vertices, run the same way by two triangles
  NonManifoldVertex,   // element: the vertex where the patch touches itself
  UnusedVertex,        // element: the vertex
  Disconnected,        // element: a vertex not joined to vertex 0
  Closed,              // no boundary
  Hole,                // element: a vertex on a second boundary loop; value: the loops
  NormalAgainstFace,   // element: the vertex; other: the triangle whose front it points behind
  // Folded, or no larger than its positions' rounding (folded flat, or too thin); the sentence says
  // which. element: the first such cell; other: its triangle; value: its volume, m^3.
  InvertedCell,
};
const char* shell_refusal_name(ShellRefusalKind kind) noexcept;

struct ShellRefusal {
  ShellRefusalKind kind = ShellRefusalKind::None;
  u32 element = 0;
  u32 other = 0;
  f64 value = 0.0;
  std::string sentence;
};

// Builds the region, as a definition holding it and nothing else: its nodes, cells and material,
// the node sets `outer` and `inner`, and a `Fixed` attachment of `inner` to the anchor. It carries
// no state and no load: those are the caller's to add. False with `refusal` filled (when given) and
// `out` empty otherwise.
//
// A `Bone` anchor is data only so far: the validators accept it and `build_soft_body` refuses it
// until it can follow a bone (roadmap C56, stage A1). A `World` anchor is held where it rests.
bool build_shell_region(const ShellPatch& patch, const ShellRegionOptions& options, TissueFile& out,
                        ShellRefusal* refusal = nullptr);

}  // namespace engine::tissue
