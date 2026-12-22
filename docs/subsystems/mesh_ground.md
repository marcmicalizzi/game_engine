# mesh_ground (domain)

**Purpose.** "How high is the ground at x, z", answered from triangles (roadmap T149, [the static-asset world](../experiments/static-asset-world.md#the-rows-this-implies)). Every rule that stands something on the ground, checks that it does, or looks for a water body's bottom asks a `scene_gen::HeightFn` ([scene_gen](scene_gen.md)): whole millimetres from the world's origin in, metres out. A terrain answers it from a formula. A ground somebody modelled is triangles and had no answer; `MeshGround` is built once from them and gives one, from any thread, without allocating.

**No reader uses it yet.** This is the query alone (T149, 2026-12-22). A scene cannot mark a `Mesh` as its ground, and the renderer's scene reader still says nothing about a placement off a hand-made one; both are what is left of the row.

**Why this shape.**

- **Triangles in, not clusters or a scene.** The module takes spans of positions and indices, a place and a linear part, so it needs no mesh format and no schema: whoever holds clusters hands over the triangles of the level it wants to stand on.
- **Vertical lines and a grid, not rays and a tree.** Every question is a vertical line, so the ground's plan is all that has to be searched, and a grid finds a cell with two divisions where a tree is walked.
- **Whole numbers decide which triangle a point is in.** In floating point, two triangles can each find a point on their shared edge just outside, and a placement on that edge has no ground: rare, and different on every compiler. Here the side of an edge is an integer's sign.
- **Not a capability.** The scene reader that will ask it is not one, and a module that is not a capability may not depend on one ([ADR-0027](../adr/0027-additive-capabilities.md)). It registers nothing, and a program that builds no ground pays nothing.

**Owned data.** The triangles with a footprint (`GroundTriangle`, 36 bytes), the cells' offsets and what each cell lists. The meshes handed to `build` are read and not kept.

**Invariants.**

- A point on an edge or a corner two triangles share is covered, whichever way each is wound.
- The same answers whatever order the meshes and their triangles come in, and the same to the bit when the whole ground is moved by whole metres in x and z.
- A query allocates nothing, takes no lock and writes no member, so any number of threads may ask at once. `build` is not to be called while others ask.
- Memory follows the triangles, never the ground's area ([the index](#the-index)).
- A failed `build` gives a sentence naming the mesh and leaves the ground as it was.

**Public API.** `domain/mesh_ground/mesh_ground.h`: `GroundMesh` (what is handed in), `MeshGroundConfig` (the cell cap), `MeshGround` (`build`, `height`, `height_below` and what it was built to), and `GroundHeight`, the ground as a `HeightFn`.

**Depends on.** `base`, `containers`, `math`. The header spells `HeightFn` for itself, being a function pointer type; the tests link `scene_gen` and hold the two to be one type.

**Testing.** `tools/dev.ps1 test -Filter mesh_ground`: no case opens a device. The size table covers `GroundTriangle`. The bench is `engine_mesh_ground_bench` ([below](#what-it-costs)).

**Performance notes.** A query reads two offsets, then a reference and a triangle for each one its cell lists; a triangle whose box does not hold the point is turned away before any product. There are no tunables: `max_cells` is a field of the config, which an app may fill from one.

## What it answers

`height` gives the **highest** surface over or under the point, and false, writing nothing, where there is no triangle. `height_below(x, z, below_y)` gives the highest **at or under** `below_y`: asked from beneath a bridge's deck it is the ground there, and a surface at exactly `below_y` counts.

**Where there is no ground.** A `HeightFn` has to answer everywhere, so `GroundHeight` pairs a ground with a fallback: another `HeightFn` (the terrain a city's tiles lie on) or, with none, a constant height. A rule that must tell "no ground" from "ground at the fallback's height" asks `MeshGround::height`.

**What is refused**, each with a sentence: an index past its mesh's positions, an index count that is not three a triangle, a position or transform that is not finite, more than 2^28 triangles, a cell cap outside 4 to 2^30, and a ground that reaches more than 131,072 m from its middle. Only positions that a triangle names are read. No triangles at all is a ground that answers nowhere.

## The edge rule

**Steps.** The ground's origin is a whole metre near its middle, and every corner's x and z are rounded to a whole number of **steps** from it, a power of two to the metre: the finest that keeps the farthest corner within 2^24 steps, so a float32 holds each one exactly. A ground reaching 1 m has steps of 2^-24 m, one reaching 1 km of 2^-14 m (0.06 mm), one reaching 131 km of 2^-7 m (8 mm). Heights are float32 metres from the origin and are not rounded to steps.

**The side of an edge is exact.** Measured in thousandths of a step, a corner is 1000 times its steps and a query's point its millimetres times the steps in a metre: whole numbers both. The edge function of the two is under 2.3 x 10^18, which an i64 holds. So two triangles with a corner in common have it at one place, their shared edge's functions are each other's negatives, and no point is outside both.

**An edge is one step wide.** Corners that are not shared can still mean one line: two meshes each with its own transform, a tile against its neighbour, a corner part-way along another triangle's edge. Each rounds its own way, and a point may fall between. Each corner is moved by at most half a step along each axis, so two roundings of one line whose ends differ by (dx, dz) stand at most (|dx| + |dz|) / length steps apart. A point that far outside an edge or nearer is covered, and as both triangles allow it, no seam of that kind answers "none". The same width covers a query on the outermost edge of a mesh whose float32 corner fell short of the round number a caller asks at.

**What it does not close.** A gap wider than that is a gap: two tiles modelled a millimetre apart have no ground between them.

A height is the plane through the three corners, held within the triangle's own heights, so the point a step outside a steep triangle is at its edge and not on the plane carried past it.

## What has no footprint

A vertical wall covers no ground, and rounded to steps it can come out as a sliver of a step with a slope of thousands of metres to the metre. Three corners on one line in plan, each moved by up to half a step an axis, have a doubled area of at most the longest edge's |dx| + |dz| and four steps; a triangle with no more than that is left out and counted in `upright()`. The strip it would have covered is no wider than its neighbours' edges reach. A wall that leans by more than a step or two has a footprint, and is ground: whoever wants only what can be stood on leaves the walls out of what it hands over.

## The index

The cells are squares counted from the origin by floor division, because C++'s own rounds towards zero and would lay the cells either side of the origin on each other. A cell lists every triangle whose box, grown by a step, touches it, in compressed rows: one array of offsets, one of triangles.

A cell's side starts at the mean of the footprints' longer sides and grows until two things hold:

- there are no more cells than `max_cells`, nor than two a triangle (four at the fewest);
- the cells list no more than eight triangles for each there is, and one a cell.

So the ground holds 36 bytes a triangle, 4 a cell and 4 a reference: at the most 36 + 8 + 40 bytes a triangle, whatever its area. The second rule is for a few triangles much larger than the rest: a kilometre's slab under a hundred thousand paving stones is listed in every cell it covers. What it costs is a longer list in each cell, and a ground of two very different scales is quicker as two grounds.

## What it costs

`engine_mesh_ground_bench` builds a million triangles (1000 by 500 quads of 0.25 m) and asks a million heights of them, at random and along the patch's diagonal. `mesh_ground.build` records the ground's bytes beside its triangles, so bytes over items is the bytes a triangle. It has not been run on a quiet machine yet, and no figure is claimed here until it has.

Written 2026-12-22; not compiled or run.
