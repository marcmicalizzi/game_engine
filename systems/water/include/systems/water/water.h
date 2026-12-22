#pragma once

// The water capability (ADR-0027; docs/subsystems/water.md; roadmap S63; plan 05 §5.15 "Fluids and
// water surfaces"): a scene's water bodies (`engine.scene.WaterBody`) as surfaces the renderer
// draws and a walker wades in.
//
// **What it owns.** A body's shape and level, read and checked once (`Body`, `read_body`); the
// surface as a mesh with the depth under every vertex (`build_mesh`, `mesh_glb`), written once
// under a name that is the hash of its bytes and clustered by the renderer's derived-data cache
// like any mesh; the depth at a point (`depth_at`), which is what a walker wades by; and the
// placement generator "water" (src/scene_generator.cpp) the renderer's scene reader expands a
// scene's `water` block through. **What it does not.** It shades nothing: the water material is a
// class of the renderer's material table and the resolve's water branch (`gfx::k_material_water`,
// domain/gfx/shaders/water.slang), which are not capabilities, and the renderer packs a body's
// shading numbers itself (`renderer::SceneWater`). Nothing here simulates: the waves are a
// function of position and time drawn by the resolve, and refraction of what is under the surface,
// swimming, buoyancy and a ripple map are stage 2 (roadmap S86).
//
// Registration points (ADR-0027 decision 2): a placement generator (scene_gen.h), registered from
// src/scene_generator.cpp — the only one; no schema of its own (the block is the scene format's),
// no scheduler entry (nothing ticks), no render pass (the surface is an instance), no protocol
// method, no tunable of its own (`water.open_reach` is scene_gen's: every reader of a body asks
// it). Determinism: every number is a function of the block and the ground, in f32
// and f64 + - * / and sqrt — the circle's points are a polynomial sine of this file's own, not the
// C library's — so the mesh is the same bytes from every toolchain.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/scene_gen/open_reach.h>
#include <domain/scene_gen/scene_gen.h>

#include <schemas/scene.h>
#include <span>
#include <string>
#include <string_view>

namespace engine::water {

// The placement generator's registered name, which the renderer's scene reader asks the registry
// for (systems/renderer/src/scene_water.cpp).
inline constexpr std::string_view k_generator = "water";

// The mesh builder's version: part of every mesh file's bytes, so a change that makes an old file
// wrong names a new one.
inline constexpr u32 k_mesh_version = 1;

// **A body that fills** (the block's `shape.fill`; water.md, "A body that fills"; roadmap S97): the
// lattice its flood ran on, about the seed. Node (i, j) stands at body-local (origin.x + i spacing,
// origin.y + j spacing), row j along +z, and `value[j * nx + i]` is the level less the ground
// there where the node is in the flooded region (> 0), and at most `-k_fill_outside` where it is
// not — the ground at or above the level, or a hollow below it the flood did not reach. The region
// is the nodes that are positive; its edge is where the bilinear value crosses zero, which is what
// the mesh, `inside_distance` and `depth_at` all read, and `loops` are that edge traced (marching
// squares) and simplified to a quarter of the spacing: `loop_starts[k]` the first point of loop k,
// the points metres from the centre in (x, z).
inline constexpr f32 k_fill_outside = 1e-3f;
struct FillRegion {
  f32 spacing = 0.0f;
  Vec2 origin{};
  u32 nx = 0;
  u32 nz = 0;
  Vector<f32> value;
  // A bounded fill's (W188): 1 where the node is outside the bound, which is then where the region
  // is **cut** — its edge on a lattice edge to such a node is the bound's own crossing of that
  // edge, found exactly, and wherever the ground there is below the level that edge is not a shore.
  // Empty for a fill with no bound, so its bytes are the ones they were.
  Vector<u8> bound_out;
  u32 inside = 0;     // nodes in the region
  u32 crossings = 0;  // lattice edges the region's edge crosses: the mesh's boundary vertices
  Vector<Vec2> loop_points;
  Vector<u32> loop_starts;
};

// One body as this capability uses it: the block's shape about its centre, metres.
struct Body {
  std::string name;
  f64 level_m = 0.0;
  // The circle's centre, or the polygon's centroid: x and z, y the level. What the mesh is measured
  // from and its instance stands at (ADR-0053).
  WorldPos center{};
  // A circle's radius; 0 for a polygon.
  f32 radius_m = 0.0f;
  // A polygon's points less the centre, (x, z), counter-clockwise about +y (x towards -z); empty
  // for a circle. Any simple polygon (W188); `polygon` holds the same points in f64, which is what
  // `in_outline` and `inside_distance` ask (scene_gen/water_outline.h), and `outline` the f32 the
  // mesh's vertices are.
  Vector<Vec2> outline;
  Vector<WorldPos> polygon;
  // Whether every edge of the polygon turns the same way seen from its centroid: then its mesh is
  // the rings to a fan it always was, byte for byte; any other polygon is meshed by the lattice
  // clipped to it exactly (`build_polygon_mesh`). A property of the points, not a switch.
  bool star = false;
  // A fill's bound (the block's `shape.fill.bound`, W188), its points less the seed in f64; empty:
  // none.
  Vector<WorldPos> bound;
  f32 shore_m = 2.0f;
  // **Open water** (the block's `open`; water.md, "To the horizon"): the outline is the near shore
  // of a sea that goes on past it wherever the ground is below the level. The mesh and the depth
  // map are the closed body's, byte for byte; what differs is what is drawn past the outline (the
  // renderer's) and where `depth_at` finds water.
  bool open = false;
  // **Where an open body's water can get to** (scene_gen/open_reach.h; water.md, "Where its water
  // can get to"; roadmap W325): past the outline, a point this mask calls dry holds none. Its
  // holder's to fill, as `region` is: the flood needs the ground, and the scene's read has run it
  // (`TerrainDesc::exclusion`'s `open_reach`). Empty, and `read_body` leaves it so: every hollow
  // below the level is the sea's.
  scene_gen::OpenReach reach;
  // A body that fills: its centre is the seed (x and z, y the level), and `region` is empty until
  // `fill_body` has flooded the ground, which needs the ground and so is not `read_body`'s.
  bool fill = false;
  f32 fill_extent_m = 0.0f;
  FillRegion region;
  // The wet band and the foam line (the block's `wet_m` and `foam_m`; water.md, "The shore").
  f32 wet_m = 0.3f;
  f32 foam_m = 0.6f;
  // The swash's (the block's `wind_m_s`, `fetch_km`, `tide_m` and `drain_s`; water.md, "The
  // shore"; roadmap S94): the renderer's GPU scene turns them into the shore record. `tide_m` is
  // an open body's alone (a closed body's reads 0 here); the depth map's bank covers it.
  f32 wind_m_s = 0.0f;
  f32 fetch_km = 100.0f;
  f32 tide_m = 0.0f;
  f32 drain_s = 20.0f;
  // An open body's swell (the block's `swell_height_m` and `swell_period_s`; water.md, "The
  // swell"; roadmap S102): the rim and the rings at the outline are sized by it where it is the
  // larger wave. 0 for a closed body.
  f32 swell_height_m = 0.0f;
  f32 swell_period_s = 0.0f;
  // **A body drawn from a live state** (the block's `shape.grid`; water.md, "A body drawn from the
  // live state"; roadmap W192): `grid_nx` by `grid_nz` cells `grid_cell_m` wide, the centre the
  // grid's (x and z; y the level), `grid_corner` cell (0, 0)'s low corner with y the state's datum.
  bool grid = false;
  u32 grid_nx = 0;
  u32 grid_nz = 0;
  f32 grid_cell_m = 0.0f;
  WorldPos grid_corner{};
  bool circle() const noexcept { return !fill && !grid && outline.empty(); }
  bool filled() const noexcept { return fill && region.nx > 0; }
};

// The block, checked: exactly one shape, a positive radius, a simple polygon (W188: any, in either
// winding; a point repeated, an edge meeting another or no area refused naming it), a fill's bound
// the same and holding its seed, finite numbers, the shading numbers in range. False with a
// sentence (no path; the caller adds where it is).
bool read_body(const scene::WaterBody& block, Body& out, std::string* error);

// Whether (x, z), metres from the body's centre, is inside its outline, and how far inside: for a
// circle the distance to its edge, for a polygon the distance to its nearest edge
// (`scene_gen::water_polygon_signed_distance`; until W188 the distance along the ray from the
// centre), for a body that fills its region's value. Negative outside.
f32 inside_distance(const Body& body, f32 x, f32 z) noexcept;

// **Inside the outline** (W188): the one answer the depth, the point query and the mesh's checks
// take — a circle's disc, a polygon's inside (`scene_gen::water_polygon_contains`, the rule the
// placements' exclusion and the content build's flow solve ask too), a flooded fill's region
// (inside its bound where it has one), and an unflooded fill's square of `fill_extent_m` about the
// seed, inside its bound. An open body's sea past its outline is `depth_at`'s, not this.
bool in_outline(const Body& body, f32 x, f32 z) noexcept;

// **The depth at a point**: the deepest of the bodies whose outline holds the point's x and z — or,
// for an open body, wherever the point is (its sea goes on past the outline) — of its level less
// the ground's surface there, never below zero; 0 outside every body. A function of
// the point and the scene alone, so a walk that asks it replays bit for bit. `ground` absent: the
// ground is at 0.
f32 depth_at(std::span<const Body> bodies, const scene_gen::Ground& ground, WorldPos at) noexcept;

// **The depth over a floor** (W307; water.md, "Wading"): the deepest of the bodies that hold the
// point, of its level less `floor_m` — the height of what stands there, a walker's floor — never
// below zero; 0 outside every body. A body holds the point as `depth_at` finds water: a closed body
// in its outline, a body that fills in its region, and an open body in its outline or past it
// where `ground`'s surface is below its level (the ground absent at 0, as `depth_at` reads it),
// which is where the picture draws its plane. `depth_at` is this with `floor_m` the ground's
// surface at the point; nothing else changes, and `depth_at`'s own answer is the one every other
// reader keeps.
f32 depth_over(std::span<const Body> bodies, const scene_gen::Ground& ground, WorldPos at,
               f64 floor_m) noexcept;

// **The surface as a mesh** (docs/subsystems/water.md, "The mesh"): the outline sampled every
// `spacing` metres along its edge, and copies of it scaled towards the centre, `rings` of them
// `spacing` apart along the ray through each sample, closed by a fan at the centre — so every ring
// has the edge's vertex count, the strips between two rings are quads, and a vertex's distance from
// the edge is exact for a circle. Positions are metres from the body's centre at height 0 (the
// instance stands at the level), the normal is +y, and the UV is (the distance from the edge, the
// depth under the vertex), metres — the depth the level less the ground there, clamped at zero
// where the ground stands above the water. Triangles face +y.
struct Mesh {
  Vector<Vec3> positions;
  Vector<Vec3> normals;
  Vector<Vec2> uvs;
  Vector<u32> indices;
  f32 spacing = 0.0f;  // metres between edge samples, and between rings along a ray
  // **Rings closer together at the outline** (S100 stage B; water.md, "The mesh"): a body with a
  // wind has its rings `near_spacing` apart at the outline (along the longest ray), each gap
  // `1 + grade` times the one outside it until it is `spacing`, inwards and over the rim alike — so
  // a crest coming in along the rings is carried by the mesh to where it breaks, for a few rings
  // more and no more vertices a ring. No wind: `near_spacing` is `spacing` and `grade` 0, the
  // bytes the mesh always was.
  f32 near_spacing = 0.0f;
  f32 grade = 0.0f;
  u32 edge = 0;   // vertices a ring
  u32 rings = 0;  // rings, the edge included; the centre is one vertex more
  // Of them, the swash's rim (S100; water.md, "The mesh"): rings past the outline over the bank,
  // first in the vertex order; 0 for a body with no wind and no tide.
  u32 rim = 0;
  f32 max_depth = 0.0f;
};
// The vertex budget a body's mesh keeps under: the spacing grows until it fits.
inline constexpr u32 k_max_vertices = 65536;
// The spacing a body asks for: a third of its shore, within [0.25, 1] m.
f32 spacing_for(const Body& body) noexcept;
// A body that fills is meshed by `build_fill_mesh` (below) from its region; an unflooded one has
// an empty mesh. The circle and a star-shaped polygon are rings to a fan, the bytes they always
// were; any other polygon is `build_polygon_mesh`'s, and false with its sentence when that refuses.
bool build_mesh(const Body& body, const scene_gen::Ground& ground, Mesh& out,
                std::string* error = nullptr);

// **A polygon of any shape** (src/outline_mesh.cpp; water.md, "A polygon of any shape"; W188): the
// lattice at the body's spacing (grown by a quarter until the mesh keeps under `k_max_vertices`),
// each cell the polygon's boundary does not cross whole or absent, and each cell it crosses clipped
// to it exactly — the boundary's own points (the polygon's corners and its crossings of the
// lattice's lines, each made once and shared by the two cells it divides) chained round the cell's
// corners (Weiler and Atherton's walk against a rectangle) and ear-clipped — so the mesh's edge is
// the polygon to f32 rounding, corners and all, and two cells sharing a side share its vertices.
// The lattice is placed so that no point of the polygon lies on one of its lines. The UV is (the
// distance from the edge, by a chamfer over the nodes seeded from the boundary's segments in each
// crossed cell; the depth under the vertex). No rim and no graded rings, as a fill has none. False
// with a sentence naming the body, and an empty mesh, when no spacing of the 64 grown by a quarter
// keeps the mesh under its budget (a polygon of more points than `k_max_vertices`) or no lattice
// can be laid clear of the points (W188, 2026-11-27: until then the empty mesh came with none).
bool build_polygon_mesh(const Body& body, const scene_gen::Ground& ground, Mesh& out,
                        std::string* error = nullptr);

// **The flood** (src/fill.cpp; water.md, "A body that fills"): the region of the ground below the
// body's level connected to its seed through the lattice's four neighbours, on a lattice at
// `spacing_for(body)` grown by a quarter until the mesh it makes keeps under `k_max_vertices`,
// within `fill_extent_m` of the seed in x and z. False with a sentence when the seed's ground is
// at or above the level, or the flood reaches the bound (the level spills out of the hollow). The
// region is a function of the ground at the lattice's nodes alone — the flood on integer indices,
// the trace in f32 + - * / — so it is the same bits at any job count and on every toolchain.
bool fill_body(Body& body, const scene_gen::Ground& ground, std::string* error);
// The region's bilinear value at (x, z), metres from the centre: about the depth inside the region
// (positive), at most zero outside it and outside the lattice; -1 for a body not yet flooded.
// `inside_distance` answers this for a body that fills.
f32 fill_value(const Body& body, f32 x, f32 z) noexcept;
// **The general mesher**: the lattice's cells over the region, a cell whose four nodes are inside
// two triangles and a cell the edge crosses clipped to the edge by marching squares (its inside
// polygon, the edge's points on the lattice's edges where the bilinear value is zero, fanned), so
// the mesh covers the region and nothing above the level at the nodes, and two cells that share a
// lattice edge share its vertices. A saddle is joined when the cell's mean is inside. The UV is
// (the distance from the edge, by a chamfer over the nodes; the depth under the vertex), as the
// rings' is.
void build_fill_mesh(const Body& body, const scene_gen::Ground& ground, Mesh& out);
// **A live body's mesh** (W192): one vertex at every cell's centre, row z along +z, metres from the
// grid's centre, parked at -(max_depth + k_grid_park_m) under the level, +y normals, two triangles
// a cell facing +y; the UV is (a distance from the edge past any shore, so the still shore's fade
// is off; the depth under the vertex). Empty past `k_max_vertices` (`read_body` refuses that grid
// first).
void build_grid_mesh(const Body& body, const scene_gen::Ground& ground, Mesh& out);
// A grid's vertex (x, z) less the grid's centre, as the mesh and a renderer's descriptor both name
// it: cell (i, j)'s centre.
Vec2 grid_vertex(const Body& body, u32 i, u32 j) noexcept;
// What a live body's UV.x carries in place of the distance from the edge.
inline constexpr f32 k_grid_edge_m = 1000.0f;
// How far under the deepest ground a grid's rest pose stands (the rim's park, gfx::k_water_bank_park_m).
inline constexpr f32 k_grid_park_m = 0.05f;

// The mesh as a GLB: positions, normals, TEXCOORD_0 and indices, one primitive with one material
// named "water" whose base colour is `shallow` and roughness `roughness` — what stage 1 drew, and
// what every reader that is not the resolve's water branch still draws.
Vector<u8> mesh_glb(const Mesh& mesh, Vec3 shallow, f32 roughness);
// The file a mesh is written to on its own: "water-<hash of its bytes>.glb". A body's mesh and
// depth map go under `body_file_stem` instead, which covers both.
std::string mesh_file_name(std::span<const u8> glb);

// **The depth map** (docs/subsystems/water.md, "The depth map"): the depth under the body on a
// square grid over its bounding square, from the same `Ground::surface` the vertices sample, at a
// quarter of the mesh's spacing (`size` within [k_depth_map_min, k_depth_map_max] texels a side).
// The mesh's vertex depths draw the ground as a piecewise-linear surface over its rings and fan,
// whose facets the eye sees through the water (rings and trapezoids in the bottom's colour); the
// resolve samples this map bilinearly instead, so the bottom it shades follows the ground and not
// the triangles. Texel (i, j)'s centre is body-local (origin.x + i texel_m, origin.y + j texel_m),
// row j along +z; its depth is **signed** (version 2, roadmap S94): `texels[j * size + i] / 65535
// * (depth_max + bank_max) - bank_max`, metres (`depth_map_depth`) — positive under the level, and
// on the bank the ground's height above the level as a negative depth, down to `-bank_max`, so the
// shore's slope is known on both sides of the waterline and the swash knows how high the bank
// stands. 16 bits over the body's own range: a 2.3 m pool with a 2 m bank keeps 0.07 mm. A
// version-1 file (the bank clamped at zero) is read with `bank_max` 0, as before.
// Version 3 (S100 stage B) adds what the mesh resolves — `mesh_far_m`, `mesh_near_m` and
// `mesh_grade`, the mesh's `spacing`, `near_spacing` and `grade` — which the renderer's lift holds
// every wave against, since it may not ask this capability.
inline constexpr u32 k_depth_map_version = 3;
inline constexpr u32 k_depth_map_min = 64;
inline constexpr u32 k_depth_map_max = 1024;
// How high a bank the map stores: the larger of 2 m and twice the tide plus a metre, so the swash
// and the tide's range are in it and a hill beside a pool does not spend the 16 bits.
inline constexpr f32 k_depth_map_bank_min = 2.0f;
// A grid body's map (R265) stores all of its ground instead, the bank its highest texel over the
// level, so a live surface lifted anywhere over the grid finds the ground under it; its range (the
// deepest plus the bank) is held to 655.35 m, where one of the 65,535 steps is a centimetre (a film
// fades over its last 3 cm), and ground higher than that over the deepest is clipped.
inline constexpr f32 k_grid_depth_map_range_m = 655.35f;
struct DepthMap {
  u32 size = 0;            // texels a side; 0 is no map
  Vec2 origin{};           // body-local (x, z) of texel (0, 0)'s centre, metres
  f32 texel_m = 0.0f;      // metres between texel centres
  f32 depth_max = 0.0f;    // the deepest texel's depth
  f32 bank_max = 0.0f;     // the highest bank stored, metres above the level (0: version 1)
  f32 mesh_far_m = 0.0f;   // the mesh's spacing (versions 1 and 2: four texels)
  f32 mesh_near_m = 0.0f;  // its rings' spacing at the outline (versions 1 and 2: four texels)
  f32 mesh_grade = 0.0f;   // the rings' spacing's growth per metre in from the outline
  Vector<u16> texels;      // size * size, rows along +z
};
// Texel (i, j)'s signed depth, metres.
f32 depth_map_depth(const DepthMap& map, u32 i, u32 j) noexcept;
void build_depth_map(const Body& body, const Mesh& mesh, const scene_gen::Ground& ground,
                     DepthMap& out);
// The map as a file: a 44-byte header — "EWDM", the version, the size, bank_max (version 1: 0),
// origin x and z, texel_m, depth_max and (version 3) mesh_far_m, mesh_near_m and mesh_grade as
// little-endian u32 and f32 — then the texels as little-endian u16. Versions 1 and 2 (a 32-byte
// header) are read. The
// renderer's scene reader reads it (systems/renderer/src/scene_water.cpp; the layout is mirrored
// there, since the renderer may not call a capability, and `water_scene_tests.cpp` holds the two
// to each other).
Vector<u8> depth_map_bytes(const DepthMap& map);
bool read_depth_map(std::span<const u8> bytes, DepthMap& out, std::string* error);
// The name both of a body's files take, "water-<hash of the GLB's bytes and the map's>": the mesh
// is `<stem>.glb` and the map `<stem>.depth`, beside it, so the one key covers both and the reader
// finds the map from the mesh's path.
std::string body_file_stem(std::span<const u8> glb, std::span<const u8> map);

// The generator's parameters, as the reader hands them: `{"bodies": [<WaterBody>...]}`, of which at
// most one is open (a scene's sea is one plane at one level; `open` refuses a second with a
// sentence). Its `expand` makes one mesh and one placement per body but a claimed one (below), in
// the block's order — with none claimed, mesh k and instance k are body k, which is the contract
// the renderer's reader names a body's material by — the instance at the body's centre and level,
// unrotated.
//
// **A claimed body** (`claimed`, its index in `bodies`, as `"claimed"`; W227, water_live.md,
// "Beside baked water"): the body a live domain starts from, which the domain draws. `open` reads
// and checks it as every body (`read_body`, the one open body a scene), so every error names a body
// by its place in the block; `expand` makes no mesh and no placement of it, so the meshes are the
// other bodies' in the block's order, each placement naming its mesh. `k_no_claimed_body`: none.
inline constexpr u32 k_no_claimed_body = ~0u;
JsonValue generator_params(std::span<const scene::WaterBody> bodies,
                           u32 claimed = k_no_claimed_body);

// A sine and cosine in f64 from + - * / alone (a range reduction and a polynomial), so the circle's
// points are the same bits on every toolchain; within 1e-15 of the true values.
void sin_cos(f64 radians, f64& s, f64& c) noexcept;

// **Where a body's outline cannot reach** (W246; water_live.md, "Beside baked water"): a grid over
// a rectangle of the world, `k_outline_index_cell_m` cells doubled until it is at most 512 a side,
// each cell marked near unless every place in it lies outside the body's outline and further than
// `reach_m` and a slack from every edge of it and from its centre. At a place in a cell not marked,
// the two outline questions `body_drawn_at` asks (inside the outline; inside it once pulled
// `reach_m` towards the centre) answer no for certain, so they are not asked: the answer is the
// same and the walk over the polygon's edges is not made. Built for a polygon, whose question walks
// every edge; a circle, a fill or a grid gets an empty index, which marks every place near.
inline constexpr f64 k_outline_index_cell_m = 4.0;
struct OutlineIndex {
  f64 x0 = 0.0;  // the grid's low corner in the world, metres
  f64 z0 = 0.0;
  f64 cell_m = 0.0;
  u32 nx = 0;
  u32 nz = 0;
  Vector<u8> near;  // nz rows of nx: 1 where the outline must be asked
};
OutlineIndex outline_index(const Body& body, f32 reach_m, f64 x0, f64 z0, f64 x1, f64 z1);
// Whether the outline must be asked at world (x, z): always outside the grid.
bool outline_near(const OutlineIndex& index, f64 x, f64 z) noexcept;

// How far past its outline a body's mesh draws its swash's rim (S100; "The mesh"): the rim's
// outermost ring, first in the vertex order, against the outline's ring, sample by sample along
// the rays the mesh scales them on; the widest of them. 0 for a mesh with no rim.
f32 rim_reach(const Mesh& mesh) noexcept;
// **The same reach without the mesh** (W249; water_live.md, "Beside baked water"): the rings' plan
// `build_mesh` lays its vertices from (the edge's samples, the spacing grown to the budget, the
// rim's rings over the ground), and the reach `rim_reach(const Mesh&)` reads off the vertices,
// taken by the same arithmetic from the samples, so the two are the same bits for every body; none
// of the mesh's vertices, depths or triangles is made. 0 for a fill, a grid and a polygon that is
// not star-shaped, which are meshed with no rim.
f32 rim_reach(const Body& body, const scene_gen::Ground& ground);
// **The most a body's rim can reach, read from no ground** (W273; water_live.md, "Beside baked
// water"): 0 where `rim_reach` is 0 whatever the ground (a fill, a grid, a polygon that is not
// star-shaped, a body with neither a wave nor a tide); `k_rim_reach_most_m` for a body with a wave
// (a wind or a swell), whose rim's rings `rim_rings` lays within 60 m of its outline after a first
// gap of at most a metre, the reach's f32 rounding a few steps of the outline's furthest sample,
// held under the 1 m margin by refusing a sample past `k_rim_bound_far_m`; and infinity (no bound)
// for a body with a tide and no wave, whose rings are the plan's spacing apart, which the budget
// grows, or with a sample further out than that.
inline constexpr f32 k_rim_reach_most_m = 61.0f;
inline constexpr f32 k_rim_bound_far_m = 100000.0f;
f32 rim_reach_bound(const Body& body);

// **A body's question beside a live domain, prepared once** (W273; water_live.md, "Beside baked
// water"): the outline's index over the places the rule asks, built with the most the rim can
// reach (`rim_reach_bound`), and the rim's own reach (`rim_reach(body, ground)`, which reads the
// ground along the whole outline) planned only when a place the index marks near is first asked —
// or at once where there is no bound. A body whose outline cannot come within the rim's most of
// any place asked never plans its rings, and its answer is the sea's alone (an open body) or no.
// The answer at every place is `body_drawn_at`'s with the rim's true reach and no index: a cell the
// bound leaves unmarked is unmarked by the true reach too, which is no wider. Once planned, the
// index is built again over the same places with the reach itself.
struct BodyFootprint {
  f64 x0 = 0.0;  // the places asked, world metres
  f64 z0 = 0.0;
  f64 x1 = 0.0;
  f64 z1 = 0.0;
  OutlineIndex index;
  f32 rim_m = 0.0f;
  bool rim_known = false;
  u32 rim_plans = 0;      // 0 or 1: whether the rim's reach was planned
  u64 outline_tests = 0;  // `in_outline` calls made, as `body_drawn_at` counts them
};
void body_footprint(const Body& body, const scene_gen::Ground& ground, f64 x0, f64 z0, f64 x1,
                    f64 z1, BodyFootprint& out);
// The rim's reach planned if world (x, z) needs it and it is not known yet; true when it planned.
bool body_footprint_rim(const Body& body, BodyFootprint& footprint, const scene_gen::Ground& ground,
                        f64 x, f64 z);
// `body_footprint_rim`, then `body_drawn_at` with the rim's reach and the index.
bool body_footprint_drawn_at(const Body& body, BodyFootprint& footprint,
                             const scene_gen::Ground& ground, f64 x, f64 z);

// **Whether a body is drawn at world (x, z)** (W223's question beside a live domain; water_live.md,
// "Beside baked water"; here since W246, so that the bound and the answer it keeps are one
// module's): inside its outline (`in_outline`), within `rim_m` (`rim_reach`) of it along the ray
// from its centre, as the rim's rings are laid, or, for an open body, over ground below its level
// (`depth_at`). With `index`, a place it does not mark near asks neither outline question.
// `outline_tests`, when given, counts the `in_outline` calls made.
bool body_drawn_at(const Body& body, f32 rim_m, const scene_gen::Ground& ground,
                   const OutlineIndex* index, f64 x, f64 z, u64* outline_tests = nullptr) noexcept;

}  // namespace engine::water
