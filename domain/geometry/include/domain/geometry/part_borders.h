#pragma once

// **The borders the parts of one mesh share** (docs/subsystems/geometry.md, "Part borders: locked
// where two parts meet"; roadmap G346).
//
// An imported mesh is built one DAG a material part, and the cut picks each part's level on its
// own. Each part's simplifier sees an open border where the next part begins and moves it its own
// way, so at a coarse level the two no longer meet and the background shows between them. A vertex
// the simplifier never moves (`AttributeSource::locked`) stays in every level, and two parts that
// both keep the border they share meet at every pair of levels the cut can put side by side.
//
// **The rule.** A position is on a shared border when, in two or more parts, it ends an **open
// edge**: an edge between two distinct positions that exactly one triangle of that part uses.
// Positions are compared by value (`position_weld_ids`), so the two parts may number their
// vertices apart, as an exporter does wherever the normals or the UVs differ. Every vertex at
// such a position is marked, in whichever part: the simplifier carries a lock to another vertex at
// the same place only from the first of them by index, so a copy left out could move.
//
// What it does not reach, each by its nature: a border no other part shares, two borders that run
// side by side without a position in common (a vertex on the other's edge, positions a rounding
// apart), and solids that only touch, whose edges are closed. It is found once from the whole
// mesh, before any part is built, so it is the same whatever order or thread the parts take.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/math.h>

#include <span>

namespace engine::geometry {

// One part of the index buffer: a glTF primitive, in practice.
struct PartBorderRange {
  u32 first_index = 0;
  u32 index_count = 0;
  // Neither gives a border nor takes a lock: an alpha-tested part, whose cards are coarsened as
  // loose islands and stand against a trunk or a wall without being sewn to it.
  bool excluded = false;
};

struct PartBorderStats {
  u32 positions = 0;  // distinct positions on a border two or more parts share
  u32 vertices = 0;   // vertices marked at them
};

// Fills `locked` with one entry per position, non-zero for a vertex on a shared border, ready for
// `AttributeSource::locked`; leaves it **empty** when no two parts share one, which is what keeps
// a mesh of one part, or of parts that do not meet, the build it was. A triangle naming a vertex
// that is not there, or two corners at one position, takes no part.
void lock_part_borders(std::span<const Vec3> positions, std::span<const u32> indices,
                       std::span<const PartBorderRange> parts, Vector<u8>& locked,
                       PartBorderStats& stats);

}  // namespace engine::geometry
