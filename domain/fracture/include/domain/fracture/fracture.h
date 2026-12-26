#pragma once

// fracture capability (ADR-0027; docs/plan/05-simulation.md §5.8, docs/subsystems/fracture.md,
// roadmap S47): a solid broken into convex chunks at build time, so that a thing that breaks at run
// time has its pieces ready.
//
// A closed convex triangle mesh and a material's law go in. Sites are placed inside the solid by
// the law, each site keeps the part of the solid nearer to it than to any other (in the law's own
// metric), and that part, a convex polytope, is a chunk. Every decision is made in integers, so the
// chunks fill the solid, overlap nowhere, and two neighbours hold the face between them as the same
// polygon, vertex for vertex.
//
// **What this is not.** It is a pattern by material and size, never a claim about one impact: where
// a blow lands and how hard is known only at run time, and the sizes of real fragments depend on
// both (docs/experiments/fracture-grounding.md). A solid that is not convex is refused by name; so
// is a metal, which bends and tears.
//
// Registration points, ADR-0027 decision 2, each wired up or not needed:
//   [x] schema types      none: the law is a plain struct until a content-build step reads one
//   [x] scheduler entry   none: nothing ticks
//   [x] render passes     none: nothing is drawn; `append_chunk_mesh` makes a mesh for whoever does
//   [ ] derived data      the content-build step is a later row's (fracture.md, "Not yet")
//   [x] protocol methods  none
//   [x] tunables          none: the ceilings are options of a build, reported when they refuse
//   [x] LOD policy        chunks have none yet (fracture.md, "LOD")
//   [x] determinism       k_determinism below
//   [x] zero cost unused  no caller, no linked code (plan 11 §11.10)
//   [x] docs, tests, size table, bench

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/math.h>

#include <span>

namespace engine::jobs {
class JobSystem;
}

namespace engine::fracture {

/// Determinism stance (ADR-0010): `derived`. A build product, the same bytes from every toolchain
/// and every thread count, never read back into a tick's hash by this module.
inline constexpr const char* k_determinism = "derived";

/// Part of every build's identity (`Fracture::content_key`): a change that moves a chunk of an
/// unchanged solid takes the next number.
inline constexpr u32 k_fracture_version = 1;

/// The most points the physics backend's convex hull takes, and so the default ceiling of a chunk
/// (docs/subsystems/fracture.md, "What physics takes"; no case builds a hull of that many).
inline constexpr u32 k_physics_hull_points = 256;

/// The most chunks one solid may have, whatever the options say: a site's index is 14 bits of the
/// key its neighbours are sorted by.
inline constexpr u32 k_max_chunks = 16384;

// ---- the law ----------------------------------------------------------------------------------

/// How a material's sites are placed.
enum class SiteLaw : u8 {
  none,    // nothing breaks this way: refused as `not_brittle`
  graded,  // blocks that halve again and again with one probability: a power law of sizes
  units,   // a lattice of laid units in courses: bricks, blocks, sawn stone
  radial,  // spokes and rings about a point: a pane
};

/// A material this kernel knows something about, for `law_of`.
enum class FractureMaterial : u8 {
  ungrounded,  // nobody has read a source for it: the isotropic law, its numbers all the caller's
  stone,
  concrete,
  brickwork,
  annealed_glass,
  timber,
  metal,  // ductile: `SiteLaw::none`
};

/// A material's law as data. Lengths are metres in the solid's own space. **A field no source gives
/// is zero in what `law_of` returns, and a zero where the law needs a number refuses the build as
/// `law_incomplete`**: the caller says it, and so owns it
/// (docs/experiments/fracture-grounding.md, "What each field rests on"). `levels` alone may stay
/// zero: no block halves, and `dimension` is not read.
struct FractureLaw {
  SiteLaw kind = SiteLaw::graded;

  /// The law's frame: the grain of timber, the length of a wall; and what stands across it: the
  /// rise of the courses, the normal of a pane. Need not be unit; `up` is made square to `along`.
  Vec3 along{1.0f, 0.0f, 0.0f};
  Vec3 up{0.0f, 1.0f, 0.0f};

  // graded
  f32 top_size_m = 0.0f;     // the side of the largest block
  f32 dimension = 0.0f;      // D of N(larger than r) ~ r^-D, in (0, 3]
  u32 levels = 0;            // how many times a block may halve, 0 to 6
  f32 grain_stretch = 1.0f;  // a block's length along the grain over its width, 1 to 16

  // units
  Vec3 unit_m{};           // a laid unit with its joint: along, up (a course), across
  u32 cells_per_unit = 2;  // chunks a unit is cut into along its length, 1 to 8
  u32 course_shift = 1;    // how many of those each course is moved by: 1 of 2 is running bond

  // radial
  Vec3 centre_m{};           // the point the spokes leave from, taken to the pane's mid-plane
  u32 sectors = 0;           // spokes, 3 to 256
  f32 first_ring_m = 0.0f;   // the radius of the piece at the centre
  f32 ring_growth = 0.0f;    // each ring's radius over the last, 1.05 to 8
  f32 radial_jitter = 0.0f;  // 0 is a regular star; up to 0.9 of the way to the next line
};

/// The law of a material, holding the numbers a source gives and zeros for the rest.
FractureLaw law_of(FractureMaterial material) noexcept;

/// The chance that a block of the graded law halves again, from its fractal dimension: 2^(D - 3).
f64 split_chance(f64 dimension) noexcept;

/// The blocks one top block becomes on average, `levels` halvings deep, while a block is as thick
/// as it is wide: (1 - p) * sum of (8p)^m for m < levels, plus (8p)^levels.
f64 graded_blocks_per_top(f64 dimension, u32 levels) noexcept;

// ---- the solid --------------------------------------------------------------------------------

/// A closed triangle mesh, counter-clockwise seen from outside, corners of a seam repeated or not:
/// vertices at one place are one vertex here. `normals`, `uvs` and `triangle_materials` may each be
/// empty; a build only checks what is given.
struct SolidSource {
  std::span<const Vec3> positions;
  std::span<const u32> indices;             // three a triangle
  std::span<const Vec3> normals;            // parallel to `positions`, or empty
  std::span<const Vec2> uvs;                // parallel to `positions`, or empty
  std::span<const u32> triangle_materials;  // one a triangle, or empty
};

struct FractureOptions {
  u64 seed = 0;                                    // mixed with the solid's content
  u32 max_chunks = 2048;                           // past it: refused, `too_many_chunks`
  u32 max_facets = 1024;                           // planes the solid's surface may have
  /// Raised past `k_physics_hull_points`, a chunk may have more corners than a physics hull keeps,
  /// and the backend drops the rest without a word: for a caller with another use for the chunks.
  u32 max_chunk_vertices = k_physics_hull_points;  // past it: refused, `chunk_too_detailed`
  /// Every site keeps this distance to its chunk's own walls, so no chunk is a sliver: it holds a
  /// ball of this radius. A site too near the surface or an earlier site is left out and counted.
  /// 1 mm is the physics backend's own hull tolerance. Never taken as less than eight steps of the
  /// working grid.
  f32 min_half_thickness_m = 0.001f;
  jobs::JobSystem* jobs = nullptr;  // null: this thread. The bytes do not depend on it.
};

/// Why a solid was not broken. Never a wrong answer in its place.
enum class Refusal : u8 {
  none,
  empty_mesh,
  bad_index,
  not_finite,
  open_mesh,           // an edge with one side
  inside_out,          // the enclosed volume is not positive
  not_convex,          // a vertex lies outside a face's plane; decompose it first
  far_from_origin,     // f32 positions could not tell two of its lattice points apart
  too_many_facets,     // over `max_facets`
  split_attributes,    // one flat face whose UVs, normals or materials are not one map
  bad_law,             // a field outside its range
  law_incomplete,      // a field the law needs is zero: no source gives it, the caller must
  not_brittle,         // `SiteLaw::none`
  centre_outside,      // the radial law's centre is not in the solid
  too_many_chunks,     // over `max_chunks` or `k_max_chunks`
  too_thin,            // no site can stand `min_half_thickness_m` from the surface
  chunk_too_detailed,  // a chunk over `max_chunk_vertices`
  inconsistent,        // a check of the kernel's own failed: a fault here, not in the solid
};

/// One sentence, for a log or a build's error.
const char* refusal_text(Refusal refusal) noexcept;

// ---- the chunks -------------------------------------------------------------------------------

inline constexpr u32 k_no_chunk = 0xffffffffu;

/// Set on a face the break makes; clear on a piece of the solid's own surface.
inline constexpr u32 k_face_interior = 1u << 0;
/// An interior face between two units: a mortar joint of `SiteLaw::units`, a line between two top
/// blocks of `graded`, between two spokes of `radial`.
inline constexpr u32 k_face_between_units = 1u << 1;

/// A chunk's face: a convex polygon, counter-clockwise seen from outside the chunk.
struct ChunkFace {
  u32 first = 0;           // into Fracture::loops
  u32 count = 0;           // corners
  u32 other = k_no_chunk;  // interior: the chunk across it. Surface: the facet it is part of
  u32 twin = k_no_chunk;   // interior: that chunk's face, the same corners in reverse
  u32 flags = 0;
  f32 area_m2 = 0.0f;
};

struct Chunk {
  u32 first_face = 0;    // into Fracture::faces
  u32 face_count = 0;
  u32 first_vertex = 0;  // into Fracture::chunk_vertices
  u32 vertex_count = 0;
  /// Which laid unit, top block or spoke this is part of: a grouping a coarser form can use. A
  /// unit's chunks together need not be convex, and in a top block need not all touch.
  u32 unit = 0;
  f32 volume_m3 = 0.0f;
  Vec3 centroid_m{};
  f32 inner_radius_m = 0.0f;  // the site's distance to the nearest wall: a ball the chunk holds
};

/// One flat face of the solid, and the source triangle whose plane and attributes it takes.
struct Facet {
  Vec3 normal{};
  u32 source_triangle = 0;
};

struct Fracture {
  /// Every corner once, in the solid's own space. Chunks share them by index, which is why two
  /// neighbours cannot differ by a bit.
  Vector<Vec3> positions;
  /// The same corners as the integers they were decided in: eighths of `step_m`, in the law's frame
  /// about `origin_m`. Exact arithmetic on chunks starts here.
  Vector<Vec3i> lattice;
  Vector<u32> loops;  // indices into `positions`
  Vector<ChunkFace> faces;
  Vector<Chunk> chunks;
  Vector<u32> chunk_vertices;  // each chunk's corners once, ascending: its hull's points
  Vector<Vec3i> sites;         // one a chunk, in whole steps
  Vector<Facet> facets;

  f64 step_m = 0.0;      // the working grid's step, a power of two
  f64 origin_m[3] = {};  // in the law's frame
  f64 frame[3][3] = {};  // rows: along, up, across, in the solid's space
  i64 metric[3] = {};    // squared distance = sum of metric[k] * delta[k]^2
  /// The solid's positions as its triangles use them, the law, the seed, the thickness and
  /// `k_fracture_version`. **Not its normals, UVs or materials**, which no chunk depends on: who
  /// stores what `append_chunk_mesh` makes, or a refusal, keys on those and the ceilings too.
  u64 content_key = 0;
};

/// What a build found and did, filled as far as it got when it refuses.
struct FractureReport {
  Refusal refusal = Refusal::none;
  u32 facets = 0;
  f64 sites_expected = 0.0;    // by the law's formula, before any is left out
  u32 sites_placed = 0;        // inside the solid
  u32 sites_left_out = 0;      // under `min_half_thickness_m` from the surface or an earlier one
  u32 slivers_closed = 0;      // face sides thinner than the lattice, gone from both neighbours
  f64 solid_volume_m3 = 0.0;   // the source mesh's
  f64 chunks_volume_m3 = 0.0;  // the chunks', summed in integers
  f64 volume_bound_m3 = 0.0;   // the most the two may differ by (fracture.md, "Volume")
  u64 bytes = 0;               // what `Fracture` holds
};

/// Breaks `source` by `law`. On a refusal `out` is empty and the report says why.
[[nodiscard]] Refusal fracture_solid(const SolidSource& source, const FractureLaw& law,
                                     const FractureOptions& options, Fracture& out,
                                     FractureReport* report = nullptr);

/// The bytes of everything a `Fracture` holds, in index order: what a golden pins.
u64 fracture_hash(const Fracture& fracture) noexcept;

// ---- a chunk as a mesh ------------------------------------------------------------------------

/// What the faces a break makes are given; the source has nothing there.
struct InteriorSurface {
  u32 material = 0;
  f32 metres_per_uv = 1.0f;  // the interior's UVs are the face's own plane, in metres over this
};

/// Triangles with a vertex a corner of a face, so a chunk's edges stay hard.
struct ChunkMesh {
  Vector<Vec3> positions;
  Vector<Vec3> normals;
  Vector<Vec2> uvs;
  Vector<u32> indices;
  Vector<u32> triangle_materials;
  Vector<u8> triangle_interior;  // 1 on a face the break made
};

/// Appends chunk `chunk`: its surface faces with the source's normals, UVs and material carried
/// over, its interior faces with `interior`'s. `source` is the one the fracture was made from.
/// `surface_only` leaves the interior out, which is how a wall that still stands is drawn.
void append_chunk_mesh(const Fracture& fracture, u32 chunk, const SolidSource& source,
                       const InteriorSurface& interior, bool surface_only, ChunkMesh& out);

}  // namespace engine::fracture
