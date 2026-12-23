#pragma once

// A convex polytope with exact corners, and the one operation done to it: cutting off what lies
// beyond a plane (docs/subsystems/fracture.md, "Exact by integers").

#include "wide.h"

#include <core/containers/vector.h>
#include <core/math/math.h>

namespace engine::fracture {

// The largest coordinate of the working grid, in units: the starting box's half side.
inline constexpr i64 k_grid_half = i64{1} << 17;

// What a face lies on: a neighbour's site (its index), a facet of the solid (this bit set), or the
// starting box, which no finished cell still carries.
inline constexpr u32 k_facet_label = 0x80000000u;
inline constexpr u32 k_box_label = 0xffffffffu;

// Kept side: a x + b y + c z <= d.
struct Plane {
  i64 a = 0, b = 0, c = 0, d = 0;
};

// The point (x / w, y / w, z / w), w > 0.
struct Corner {
  Wide x, y, z, w;
};

// The corners run counter-clockwise seen from outside. A face's plane is `ConvexCell::planes` at
// the face's own index.
struct CellFace {
  u32 first = 0;  // into ConvexCell::loop
  u32 count = 0;
  u32 label = k_box_label;
};

struct ConvexCell {
  // Corners, the approximation a cut reads split from the exact form it rarely needs.
  Vector<f64> x, y, z;
  Vector<Corner> corners;
  Vector<CellFace> faces;
  Vector<Plane> planes;  // parallel to `faces`
  Vector<u32> loop;

  void reset_box();
};

// A cut's own room, kept between cuts so that a cell in progress allocates nothing.
struct CutScratch {
  struct Crossing {
    u32 low = 0, high = 0;       // the edge's two old corners
    u32 face_a = 0, face_b = 0;  // old faces that share it
    bool shared = false;         // the second face has been met
  };
  struct Edge {
    u32 from = 0, to = 0;
  };
  Vector<i8> side;    // per old corner: -1 kept, 0 on the plane, 1 cut off
  Vector<u32> remap;  // old corner -> new
  Vector<Crossing> crossings;
  Vector<Edge> cap;
  Vector<u8> on_plane;  // per corner emitted for the face in hand
  ConvexCell next;
};

enum class CutResult : u8 {
  untouched,  // the plane meets the cell in a face, an edge, a corner or nothing
  cut,
  emptied,  // nothing of the cell lies strictly inside
  broken,   // the faces no longer close; unreachable while the arithmetic is exact
};

CutResult cut_cell(ConvexCell& cell, const Plane& plane, u32 label, CutScratch& scratch);

// The corner's place on the eighth-unit lattice.
Vec3i lattice_point(const Corner& corner) noexcept;

}  // namespace engine::fracture
