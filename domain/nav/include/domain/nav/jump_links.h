#pragma once

// Jump links found by the engine: where an agent can step off a ledge or jump a gap, offered as
// off-mesh links so a path need not walk round (plan 05 §5.11; roadmap S31, first stage).
//
// **Two steps, and only the first is here to find anything.** `find_jump_links` is a pure
// function of one tile's built mesh, the solid columns its build kept (`TileHeights`), and
// whatever neighbours the caller has: it returns a list and touches no mesh. Adding the list is
// the caller's step, and `JumpLinkSet` is that step written once — it adds to a `NavMesh` and a
// `RegionGraph`, remembers which tile each link belongs to, and takes a tile's links out of both
// when the tile goes.
//
// **Off by default.** Nothing here runs unless it is called, and a tile build that does not ask
// for `TileHeights` copies nothing and writes the same bytes (tile.h).
//
// **The method** (docs/subsystems/nav.md, "Jump links"): walk the start tile's open polygon
// edges — no neighbour, not a tile border — sample along each at `sample_step`, look outward a
// cell at a time for ground an agent can stand on, and keep the first landing whose whole path is
// clear at the agent's radius and height. A landing lower than the agent's climb and close is a
// **drop**: level off the ledge, then straight down, one way. Anything else is a **jump**: a run
// to the lip, the parabola the mover's own jump speed and gravity give from lip to lip, and a run
// on to the end, both ways when the way back is as possible. **A jump's limit is physical**: the
// air between the two lips, read from the kept voxels, and not the length between the link's
// ends, which stand a setback inside the mesh on each side (`mesh_setback`). One wrong link is
// worse than ten missing, so every doubt is a refusal: a column nobody handed over is solid.
//
// Determinism stance (ADR-0027): **hashed**. The list is a function of the inputs alone, in a
// fixed order — polygon, then edge, then distance along it — whatever order the tiles were built
// in and on however many workers; positions are rounded to the centimetre before anything is
// compared, and the arithmetic is IEEE add, multiply, divide and square root, with no C library
// transcendental, so two toolchains give the same list.

#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/math.h>
#include <domain/nav/nav_mesh.h>
#include <domain/nav/tile.h>
#include <domain/nav/types.h>

#include <span>

namespace engine::nav {

class RegionGraph;

enum class JumpLinkKind : u8 {
  Drop,  // off a ledge and down: level to above the landing, then a fall. One way.
  Jump,  // a ballistic arc across a gap, from a standing surface to another
};

const char* jump_link_kind_name(JumpLinkKind kind) noexcept;

// What the mover can do, and how finely to look. The agent's radius, height and climb are not
// here: they are the tile's own (`NavTileData::agent_radius()` and its fellows), because a link
// checked for a narrower agent than the mesh was eroded for would promise ground the mesh does
// not have.
//
// The three movement defaults are the engine's walker (`physics::CharacterConfig`: `jump_speed`
// 4.0, `gravity` 9.81, `sprint_speed` 5.0), so a link this offers is one that character can take:
// 4.0 m/s up is 0.82 m high and 0.82 s in the air over level ground, which at a sprint is 4.08 m
// of air and at its 1.5 m/s walk 1.22 m. That sprinting figure is the walker's, not a person's;
// a game that wants people's jumps sets `max_jump_distance` (docs/subsystems/nav.md, "Who a link
// is for").
struct JumpLinkParams {
  f32 jump_speed = 4.0f;  // metres a second, straight up at takeoff
  f32 gravity = 9.81f;    // metres a second squared
  f32 run_speed = 5.0f;   // the most horizontal speed a jump is flown at
  // The widest air a jump may cross, lip to lip, in metres: the figure a published jump distance
  // is. 0 leaves the arc itself as the only limit (`run_speed` times the time in the air). The
  // air is read from voxels: a gap up to a cell wider than this along the grid's axes, and up to
  // 2.33 cells wider on a diagonal, can be offered, so a mover that must never be promised more is
  // given a limit that much shorter.
  f32 max_jump_distance = 0.0f;

  // The farthest fall a link is offered for, by a drop or at the end of a jump. A choice, not a
  // cited figure (docs/subsystems/nav.md, "Grounding"): about a standing agent's own height.
  f32 max_drop_height = 2.0f;
  // How far out from the lip it steps off a drop's landing may be, past the setback the mesh
  // keeps from the foot of the face (`mesh_setback`): the room left for the ground's own shape at
  // the foot. 1 m is what a 1.5 m/s walk covers while falling `max_drop_height`.
  f32 drop_reach = 1.0f;

  // Samples along an open edge, metres apart. Neighbouring samples that found the same kind of
  // link are one stretch and give one link, the middle one.
  f32 sample_step = 0.5f;
  // Two links of one kind whose starts and whose ends are both nearer than this are one link, the
  // first in the list's order kept: what makes a ledge of many short edges give a few links.
  f32 link_spacing = 4.0f;
};

bool validate(const JumpLinkParams& params) noexcept;

// The widest air a jump crosses over level ground, lip to lip: `run_speed` times the time in the
// air, or `max_jump_distance` when that is set and less.
f32 jump_reach(const JumpLinkParams& params) noexcept;

// How far behind a real lip a mesh edge stands, from a tile's own numbers: the agent's radius
// rounded up to whole cells, which `build_tile` erodes, and the lip's own cell, which its ledge
// filter takes. A link is longer than the air it crosses by about this on each side. The one
// place the figure is computed.
f32 mesh_setback(f32 agent_radius, f32 cell_size) noexcept;

// One candidate. `start` and `end` stand on walkable polygons, at the height of the voxel floor
// under them, rounded to the centimetre. A link belongs to `start_tile` and is void when either
// tile goes.
struct JumpLink {
  Vec3 start{};
  Vec3 end{};
  TileCoord start_tile{};
  TileCoord end_tile{};
  u32 poly = 0;  // the start tile's polygon the link leaves from
  JumpLinkKind kind = JumpLinkKind::Drop;
  u8 edge = 0;  // which of that polygon's edges
  bool bidirectional = false;

  constexpr bool operator==(const JumpLink&) const noexcept = default;
};

// The same link as the mesh takes it. `radius` is how far Detour may snap each end.
OffMeshLink to_off_mesh_link(const JumpLink& link, f32 radius) noexcept;

// One tile as the generator reads it. `heights` may be null: the tile's mesh still offers
// landings, and every arc that passes over one of its columns is refused unless the start tile's
// own field reaches that far.
struct JumpLinkTile {
  const NavTileData* mesh = nullptr;
  const TileHeights* heights = nullptr;
};

// What one call looked at, for a bench and for a caller wondering why a ledge got nothing.
struct JumpLinkStats {
  u32 open_edges = 0;
  u32 samples = 0;
  u32 landings_tested = 0;  // candidate landings that reached the clearance test
  u32 blocked = 0;          // of those, refused: something solid in the way, or out of reach
  u32 unknown_columns = 0;  // landings and arcs refused for a column in no field handed over
  u32 stretches = 0;        // runs of neighbouring samples that agreed
  u32 merged = 0;           // stretches dropped as nearer than `link_spacing` to a kept link
  u32 drops = 0;
  u32 jumps = 0;
};

// Finds the links that start in the tile at `start`. `tiles` holds that tile and any neighbours,
// in any order: the list does not depend on the order, only on which tiles are there. `out` is
// replaced.
//
// `InvalidArgument` for bad parameters (a reach of 65,536 cells or more among them), a coordinate
// named twice, tiles of different grids or agents, or a start tile whose `TileHeights` is missing
// or not its own; `NotFound` when `start` is not among `tiles`. A start tile with nothing walkable
// gives an empty list and `Ok`.
Status find_jump_links(const JumpLinkParams& params, TileCoord start,
                       std::span<const JumpLinkTile> tiles, Vector<JumpLink>& out,
                       JumpLinkStats* stats = nullptr);

// What `JumpLinkSet::add` did with a list.
struct JumpLinkReport {
  u32 added = 0;
  u32 mirrored = 0;  // both-way links skipped because the set already holds their mirror image
  u32 dropped = 0;   // links the mesh had no room for (`NavMeshOptions::max_off_mesh_links`)
  u32 in_graph = 0;  // of `added`, how many the region graph was told about
  bool cap_reached = false;
};

// The links a caller added, by tile, so that a tile's going takes its links with it from the mesh
// and the region graph in one call.
//
// **The cap.** A mesh holds `max_off_mesh_links` links, authored and generated together. `add`
// takes a list in its order and stops at the first link the mesh refuses as full: that link and
// every one after it in the list are dropped, counted in `dropped`, and reported once in the log.
// So with tiles added in tile order, what is lost is the tail — the last tiles' links, and within
// a tile its highest-numbered polygons' — and nothing already added is ever displaced.
//
// **The region graph is undirected**, so only both-way links are mirrored into it: a one-way drop
// told to it would let the coarse tier promise a climb the detailed mesh refuses. The cost is the
// other disagreement, a route that exists only by a drop is unknown to the coarse tier.
class JumpLinkSet {
 public:
  JumpLinkSet() noexcept = default;
  ~JumpLinkSet() = default;
  ENGINE_NON_COPYABLE(JumpLinkSet);

  // Adds `links` to `mesh` and, when given, `graph`. `radius` is how far the mesh may snap each
  // end, `OffMeshLink`'s own default; the ends already stand on polygons, so it is slack and not
  // reach. A both-way link whose mirror image the set already holds (the neighbouring tile found
  // the same gap from its side) is skipped: `mirror_distance` is how near the swapped ends must
  // be, and the default is `JumpLinkParams::link_spacing`'s. It is held to 1,000 km; a negative
  // one, or one that is not a number, skips nothing.
  JumpLinkReport add(NavMesh& mesh, RegionGraph* graph, std::span<const JumpLink> links,
                     f32 radius = 0.6f, f32 mirror_distance = 4.0f);

  // Removes every link that starts or ends in `coord` from `mesh` and `graph`. Call it before
  // the tile is rebuilt or removed; then find and add again for it and for the neighbours whose
  // links reached into it. Returns how many went.
  u32 remove_tile(NavMesh& mesh, RegionGraph* graph, TileCoord coord);
  // Everything.
  u32 clear(NavMesh& mesh, RegionGraph* graph);

  u32 size() const noexcept { return entries_.size(); }
  u32 count_touching(TileCoord coord) const noexcept;
  // The links held, in the order they were added.
  JumpLink link(u32 index) const noexcept { return entries_[index].link; }
  OffMeshLinkId id(u32 index) const noexcept { return entries_[index].id; }

 private:
  struct Entry {
    JumpLink link;
    OffMeshLinkId id;
    bool in_graph = false;
  };
  Vector<Entry> entries_;
};

}  // namespace engine::nav
