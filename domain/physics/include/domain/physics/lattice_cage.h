#pragma once

// A lattice cage cut from a closed triangle mesh: the first stage of plan 07 §7.10's cage
// generation (roadmap C47; docs/subsystems/physics.md, "A lattice cage from a closed mesh"; the
// sources and how far each was read, docs/experiments/lattice-cage-grounding.md).
//
// The cage is **uniform**: a regular grid of cubic cells over the mesh's bounds, of which the
// cells that hold any of the solid are kept, written as the structure `build_lattice_volume` makes
// for a cube, so everything that takes a `LatticeVolume` takes a generated cage. For a box aligned
// to the grid the two are the same cage.
//
// Three properties the rest of the engine may rest on:
//
//   - **The cage contains the solid.** A kept cell is one whose open interior meets the solid or
//     its surface, so every vertex of the mesh is in a kept cell, to within one step of the
//     integer grid the cut is decided on (the longest side over 2^20), except on a part with no
//     thickness that lies exactly in a grid plane: a sheet and its back, or a fin thinner than a
//     step that rounds to one, and on a vertex that only a collapsed triangle uses. No cell's
//     inside meets those, and the vertices left out are counted
//     (`LatticeCageReport::unheld_vertices`), with the status still `Ok`.
//   - **Inside is decided in integers.** Positions are put on that grid once, and every sign after
//     it is an exact integer's, with a stated rule where one is zero. No answer depends on a
//     rounding, so the cage is the same bytes from every compiler.
//   - **A mesh that is not closed is refused** with the count of its open edges, never guessed at.
//
// One they may not: **the cage's volume is not the body's**. A uniform cage that contains a sphere
// has 1.80 times its volume at the default target and 1.53 times at 800
// (`LatticeCageReport::cage_to_mesh_volume`), and mass stays the mesh's. This sets every inverse
// mass to 1, as `build_lattice_volume` does, and no body's mass: whatever sets it shares the
// density times `mesh_volume_m3` out over the particles.
//
// It is content-build code: it allocates, it is serial, and it holds no global state, so any
// number of cages may be built at once on a job pool. It binds no render vertex and knows no
// World; the adaptive refinement is roadmap C78 and the content build's step C79.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/math.h>
#include <domain/physics/deformable.h>
#include <domain/physics/soft_body.h>

#include <span>

namespace engine::physics {

struct LatticeCageOptions {
  // How many particles to aim at (plan 07 §7.10 `cage.target_elements`; an element is a particle,
  // as `cage_size_verdict` counts them). The cage has the count nearest to it, over or under, whose
  // verdict is no worse than the target's own. So the default stays within one solve group on an
  // ambient volume, and a cage wider than that is built there only when its target asks for one,
  // and then says so (`LatticeCageReport::verdict`).
  u32 target_elements = k_cage_elements_default;
  // Plan 07 §7.10 `cage.min_feature`, in metres. A uniform cage has one cell size and the budget
  // sets it, so this moves nothing here: it is what `LatticeCageReport::missed_area` is measured
  // against.
  f32 min_feature = 0.02f;
  // The volume draws on the hero allowance (ADR-0029): `cage_size_verdict`'s other argument. No
  // width is a warning on a hero, so a target of one solve group or less may come out over it.
  bool hero = false;
  f32 edge_compliance = 1.0e-4f;   // E19's working point
  f32 volume_preservation = 0.8f;  // turned into a compliance with the cell size found
  f32 stiffness_pa = k_default_stiffness_pa;
};

enum class LatticeCageStatus : u8 {
  Ok,
  InvalidOptions,       // a zero target, or an option that is negative or not finite
  TargetRefused,        // `cage_size_verdict` refuses the target itself, on any volume
  EmptyMesh,            // no triangle, or none left once the collapsed ones are dropped
  InvalidIndex,         // indices not in threes, or one past the positions
  NotFinite,            // a position, or a corner the cage would have, that no f32 holds
  OpenMesh,             // `open_edges` edges have an odd number of triangles
  InconsistentWinding,  // `misoriented_edges` edges are run the same way by both their triangles
  NoVolume,             // closed, and its signed volume is 0 (`mesh_volume_m3`)
  SeparatePieces,       // `mesh_pieces` pieces whose cells fall into `cell_groups` groups
  Count,
};

const char* lattice_cage_status_name(LatticeCageStatus status) noexcept;

// What the cut found, filled as far as it got whatever the status.
struct LatticeCageReport {
  // --- the mesh
  u32 welded_vertices = 0;       // positions that repeat an earlier one exactly
  u32 degenerate_triangles = 0;  // no area on the cut's grid: two corners in one place, or a line
  u32 duplicate_triangles = 0;   // the same corners the same way round again (dropped)
  u32 open_edges = 0;
  u32 misoriented_edges = 0;
  u32 mesh_pieces = 0;      // connected through shared corners
  bool inside_out = false;  // wound inwards; the cage is the same
  // The size of the signed sum over the triangles: pieces that overlap count twice where they do,
  // and pieces wound opposite ways cancel. It is the solid's volume only where neither happens, and
  // a mesh whose sum is exactly 0 is refused as `NoVolume` whatever it encloses.
  f64 mesh_volume_m3 = 0.0;
  f64 mesh_area_m2 = 0.0;
  // --- the cage
  u32 resolution = 0;  // cells along the mesh's longest side
  u32 elements = 0;    // particles
  // The worse of `cage_size_verdict`'s answers for the target and for that count, which is the
  // target's, since no count with a worse one is built. `Wide` is its warning and follows the
  // target: a target of 300 on an ambient volume says it whatever the count comes to. The status is
  // still `Ok`. With any other status there is no cage and this is `Ok` and means nothing, for a
  // refused target too, so the status is read first.
  CageSizeVerdict verdict = CageSizeVerdict::Ok;
  u32 centre_cells = 0;   // cells whose centre is inside the solid
  u32 surface_cells = 0;  // cells kept only because the surface passes through them
  u32 cell_groups = 0;    // connected through shared faces
  // --- how near the cage's own surface comes to the mesh's
  // The mesh's area farther than `min_feature` from the outside of the cage, and the farthest any
  // of it is. This is what a uniform cell costs where the shape is thinner than it, and the figure
  // the adaptive stage has to bring down: 0 for a box on the grid. All of the mesh's surface is
  // counted, so where pieces overlap the parts buried inside the union are in both figures, and
  // surface that is in no kept cell is at distance 0 and shows in neither.
  f64 missed_area_m2 = 0.0;
  f64 worst_gap_m = 0.0;
  // Vertices in no kept cell, on the cut's grid, one a distinct position. 0 but for a part with no
  // thickness that lies in a grid plane and a vertex that only a collapsed triangle uses; a mesh
  // with any cannot be bound to the cage whole. It
  // counts vertices and not area: such a sheet between two held edges is outside the cage and
  // counts none.
  u32 unheld_vertices = 0;
  // The kept cells' volume over `mesh_volume_m3`; 0 unless the status is `Ok`. **The cage's volume
  // is not the body's**: mass stays the mesh's, so what sets the particles' masses makes them sum
  // to the density times `mesh_volume_m3`, and a mass taken from the cells is this many times too
  // large. It is as sound as its divisor: where pieces overlap, or a surface crosses itself the
  // same way round, the signed sum counts the overlap twice and this is too small, and may be under
  // 1; where windings cancel in the sum, as in a figure of eight, it is too large, without limit.
  f64 cage_to_mesh_volume = 0.0;
};

// A kept cell: where it is on the grid, and why it was kept. `volumes` holds six tetrahedra a cell
// in this order, so tetrahedron t is cell t / 6's.
struct LatticeCageCell {
  u16 x = 0;
  u16 y = 0;
  u16 z = 0;
  u8 centre_inside = 0;
  u8 holds_surface = 0;
};

struct LatticeCage {
  // Particles, edges and tetrahedra in grid order (z, then y, then x), as `build_lattice_volume`
  // has them; the outer faces by cell and side. `lattice.n`, and with it `lattice.index()`, is set
  // only when the cage is a whole cube, and is 0 otherwise.
  LatticeVolume lattice;
  Vector<LatticeCageCell> cells;
  u32 dims[3] = {0, 0, 0};  // cells along each axis of the grid
  f32 cell_size = 0.0f;     // metres
  Vec3 origin;              // the grid's low corner, in the mesh's frame
  LatticeCageReport report;
};

// Cuts a cage from `indices` (three a triangle) over `positions`. Corners at exactly the same
// position are one corner, so a render mesh split along its texture seams is still closed. On
// anything but `Ok` the cage is empty but for its report.
LatticeCageStatus build_lattice_cage(std::span<const Vec3> positions, std::span<const u32> indices,
                                     const LatticeCageOptions& options, LatticeCage& out);

}  // namespace engine::physics
