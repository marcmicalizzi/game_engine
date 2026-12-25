# fracture

**Purpose.** `domain/fracture` breaks a solid into convex chunks at build time, so that a thing that breaks at run time has its pieces ready ([05 §5.8](../plan/05-simulation.md#58-destruction), roadmap S47). A closed convex triangle mesh and a material's law go in; chunks that fill it, each a hull the physics backend takes as it is, come out. It is a pattern by material and size and **never a claim about one impact**: where a blow lands and how hard are known only at run time ([the grounding](../experiments/fracture-grounding.md#what-a-build-cannot-know)).

**Status (2026-12-24).** The kernel alone, built and tested with MSVC. Its golden hashes are MSVC's; GCC and Clang have not reproduced them yet. Nothing calls it.

**Why this shape.** Three choices carry the rest.

- **Exact by integers.** A break is thousands of planes through thousands of corners, many of them at the same place. Decided in floats, two neighbours disagree now and then about which side a corner is on, and the wall between them opens or overlaps. So the solid is taken to a grid of integers and every side is decided without rounding; what is approximate happens once, at the end, to a corner every chunk already agrees on.
- **A cell per site.** Each site keeps the part of the solid nearer to it than to any other. Such cells are convex, fill the solid, meet face to face, and each can be built without knowing any other's result, so threads change nothing.
- **The material is data.** Grain, brick and spokes are three ways to place sites and one metric; the kernel that cuts is the same for all.

**Why domain.** It owns one kind of data and needs only `core/`: no entity, no device, no document. Whatever keeps chunks alive as bodies is a system's and sits above it.

## What a break keeps

Every line has a case in `tests/` that needs no device, over a box, a box turned off every axis, a barrel of 74 faces, a wedge, a wall, a pane and a beam (`check_promises` in `tests/solids.h`).

A **step** is the working grid's, a power of two between 1/260,096 and 1/130,048 of the solid's longest side: 7.6 µm for one metre. Corners are kept in eighths of it.

- **Convex.** No corner of a chunk stands more than √3/16 of a step outside the plane of any of its faces: under a micrometre for a one-metre solid.
- **No overlap.** Every corner of a chunk is on its own side of the wall with *every* other site, to the same √3/16.
- **One polygon, two chunks.** The face between two neighbours is the same corners in reverse order, by index into one table (`Fracture::positions`), not merely by value. Each build checks it and refuses as `inconsistent` if it is ever untrue.
- **Closed.** Each chunk's edges are walked once each way.
- **Volume.** The chunks' volumes, summed in integers, differ from the source's by at most three steps times the source's area. A facet's plane passes within two steps of its vertices and rounding a corner moves it √3/16, which makes 2.11 to first order; three leaves room for the second. The walls between chunks add nothing to it: both sides fan the shared polygon from the same corner, its least, so what a wall gives one chunk it takes from the other to the last integer. A box whose corners are on the grid comes out exact. The bound is `FractureReport::volume_bound_m3`, and a build that broke it would be refused.
- **No slivers.** Each chunk holds a ball of `min_half_thickness_m`. A site that would not leave room for one is left out and counted (`sites_left_out`).
- **Marked.** A face the break made has `k_face_interior`; one between two bricks, blocks or spokes has `k_face_between_units` as well. A piece of the solid's own surface names its facet, and through it the source triangle whose normal, UVs and material it carries on.

**Beside the renderer's grid.** `geometry::quantize_positions` gives each *mesh* one 16-bit grid. Chunks put into one mesh share it, and since shared corners are equal floats they land on equal grid points: a wall that still stands shows no crack. Chunks drawn as meshes of their own have a grid each, and two neighbours may then differ by up to half a step of each grid along the face between them. That face is hidden while they touch, and once they move apart nothing shows it.

## Exact by integers

- **The grid.** The solid is turned into the law's frame (grain or wall length first, then up), and its corners rounded to integers under 2^17. The step is a power of two, so coordinates that are round in binary stay themselves.
- **Facets.** Triangles in one plane to two steps are one facet. Its plane comes from its largest triangle's own corners, before rounding, as a normal of integers up to 2^36.
- **A corner** is the meeting of three planes, kept as a fraction of integers and never rounded on the way.
- **A side** is the sign of an integer below 2^167. `src/wide.h` holds 192 bits in plain portable arithmetic and lists the budget. Almost no side needs it: the same sum in `f64` settles any corner that is clearly off the plane, and only the doubtful ones, which a lattice of bricks makes by the hundred, go to the integers.
- **Rounding once.** A finished corner goes to the nearest eighth of a step by exact division. The result depends on where the corner is and not on which three planes named it, so every chunk that has it rounds it alike. A side of a face that shrinks to nothing goes from both neighbours by the same rule (`slivers_closed`).
- **Where the search stops.** A site is cut by its neighbours nearest first, until the next is too far to reach the cell. A plane that cannot reach changes nothing, so stopping early or late gives the same cell.

## The three laws

The numbers behind each, and which have no source, are on [the grounding page](../experiments/fracture-grounding.md). `law_of(material)` fills the sourced ones and **leaves the rest zero, which a build refuses as `law_incomplete`**.

- **`graded`: stone, concrete, timber, anything ungrounded.** Blocks of `top_size_m` halve with chance 2^(D−3), up to `levels` times, with one site somewhere in each block that is left. A block halves only the sides longer than half its longest, so a slab breaks in its plane. `grain_stretch` makes blocks and cells longer along the grain: the distance between sites counts for less that way, which a diagonal metric of integers says exactly.
- **`units`: brickwork, blocks.** Rows of half bricks in courses. Because the sites are a product of three rows the cells are boxes, exactly, and the bond shows only in which halves belong together (`Chunk::unit`). What is left past the last whole cell goes to that cell.
- **`radial`: a pane.** One piece at the centre, then spokes of pieces in rings that grow outward. All sites are in the pane's middle plane, so every wall runs straight through.

The seed is a hash of the solid's positions, the law's fields, the options that shape the result and the caller's number. No law asks what made the mesh: the caller says the material, from a property any asset can declare.

## What it refuses

A refusal has a name (`Refusal`), a sentence (`refusal_text`) and an empty result, never a wrong answer in its place.

- **A solid that is not convex** (`not_convex`), to two steps. Clipping cells to a hollow or an L would need them to be cut into convex parts, and filling the hollow in would be the silent wrong answer. A caller hands in convex pieces, one at a time; decomposition is [not yet](#not-yet).
- **A flat face with two maps** (`split_attributes`): two materials, a UV seam or a crease within one plane. A chunk's face there has one source triangle to take its attributes from.
- **A mesh that is no solid**: open, inside out, not finite, or an index out of range.
- **A solid too far from its origin** (`far_from_origin`), beyond 2^20 steps or four to eight times its size, where an `f32` could not tell two lattice points apart.
- **A ceiling passed**: `max_chunks`, `max_facets`, `max_chunk_vertices`. Nothing is clamped; the report has the count that passed it, which may be less than the law asked for.
- **A metal** (`not_brittle`), and a law with a number missing or out of range.

## Budgets

**Chunks**, before any is left out (`FractureReport::sites_expected`):

| Law | Chunks |
|---|---|
| `graded` | product over the axes of ⌈extent / top⌉, times (1 − p) Σ (8p)^m for m < L, plus (8p)^L; p = 2^(D−3), L = `levels`. In a slab 4 stands for 8 |
| `units` | product over the axes of extent / pitch to the nearest, the pitch along being unit / `cells_per_unit` |
| `radial` | at most `sectors` × rings + 1; the rings that fall outside the pane do not count |

For stone at D = 2.56, one top block becomes 1, 6.2 or 36.6 chunks at 0, 1 or 2 levels.

**Bytes a chunk**: 52 (`Chunk` and its site), 24 a face, 4 a corner of a face, 4 a corner of the chunk, and 24 a corner in the shared table.

| | Faces | Corners | Triangles | Corners it adds to the table | Bytes |
|---|---|---|---|---|---|
| among random sites, far from the surface | 15.5 | 27.1 | 50 | 6.8 | about 1,020 |
| half a brick in a wall one brick thick | 6 | 8 | 12 | 2 | 372 |

The first row is the published average for cells about random points, each corner shared by four; the graded law's sites are not quite random, so it is a guide.

**Ceilings.** `max_chunks` is 2,048 unless a caller says otherwise and 16,384 whatever a caller says. `max_chunk_vertices` is 256. `max_chunks` counts the chunks kept, not the blocks tried: once its largest blocks are under the ceiling, the graded law tries every block it halves them into, whatever room is asked for, so many `levels` under a large `min_half_thickness_m` can leave out millions one at a time, and the build is long.

### What physics takes

`physics::World::create_convex_hull` takes at least four points and the backend's hull keeps at most 256 (`ConvexHullShape::cMaxPointsInHull`, Jolt 5.6.0), which is where `k_physics_hull_points` comes from. **Past 256 it stops adding corners and still answers success**, so a caller that raises `max_chunk_vertices` loses the refusal that keeps a hull whole (S190). It leaves out a corner that stands within 1 mm of the hull (`ConvexHullShapeSettings::mHullTolerance`), and `min_half_thickness_m` defaults to that so no chunk is thinner than its own tolerance. `tests/physics_hull_tests.cpp` hands it every chunk of a wall, a barrel and a pane, and checks that each is taken and that its hull reaches as far as the chunk does, to 1.75 mm, a tolerance assumed and not derived; the hull's volume is not checked, since the physics module does not tell it. The file is compiled only where physics is.

The debris pool holds 256 bodies by default (`WorldOptions::debris_cap`), so a solid of 2,048 chunks cannot all fly at once. Which do is a run-time row's to choose, and `unit` is a grouping it can start from.

## LOD

**Chunks have none.** A solid that has not broken is drawn as its own source mesh and costs what it always did. One that has is its chunks:

- A wall of brick 10 m by 3 m is 98 × 44 = 4,312 half bricks, over the default ceiling, and so a caller's to split or allow. Whole, they are 51,744 triangles; with the interior left out (`surface_only`) 17,816: two sides of 8,624 and a rim of 568. The unbroken wall is 12.
- At a distance none of that is worth drawing. Built as one mesh the chunks would go through the cluster hierarchy like any other; as bodies of their own they would not.

What a later row does: draw what still stands as one mesh, and group fallen chunks by `unit` into coarser ones. Nothing here stops either, and nothing here does it.

## Not yet

- **The content-build step.** Nothing builds chunks from an asset. It needs three things no registration point offers today: an asset's declared material and law (a schema type), a derived file for the result (a section of `.clusters`, or a file of its own beside it), and a key. Most of the key is ready: `Fracture::content_key` covers the solid's positions, the law, the seed, the least thickness and `k_fracture_version`. It does not cover normals, UVs or materials, on which no chunk depends but a stored chunk mesh and a `split_attributes` refusal do, nor the ceilings: a derived file that holds either adds them.
- **A hierarchy.** The plan asks for a chunk *hierarchy* ([05 §5.8](../plan/05-simulation.md#58-destruction)) and this is one level with a label, `Chunk::unit`, which the law knows and a merge by area would have to guess. So a collapse (S48) can free a chunk or a whole unit and nothing between or above. A unit is not promised to be convex or, in a graded block, all in one piece, so as a body it is a compound of its chunks' hulls. Coarser levels, joined by the largest shared area, can be built over `ChunkFace::area_m2` and `twin` without touching the kernel.
- **Solids that are not convex.** A convex decomposition in front, whose cuts would be faces of the break like any other.
- **Six-faced pieces**, as measured rock has: a law that halves by planes.
- **A seam within a flat face**, by cutting facets where attributes change.
- **Strength.** Faces are marked and carry areas; what holds them together belongs to the support graph (S46).

**Owned data.** None that outlives a call: a `Fracture` belongs to its caller.

**Invariants.** "What a break keeps", above.

**Public API.** `include/domain/fracture/fracture.h`: `law_of`, `fracture_solid`, `append_chunk_mesh`, `fracture_hash`.

**Depends on.** `base`, `containers`, `math`, `hash`, `memory`, `jobs`. Its tests also use `physics` where it is built.

**Determinism.** `derived` (ADR-0010). The same bytes from every toolchain and any thread count: sides are integers, the floats that are left use only arithmetic, floor and square root with contraction off ([ADR-0035](../adr/0035-no-floating-point-contraction.md)), the few transcendentals are `engine::det`'s, and cells land by index. `tests/determinism_tests.cpp` pins a hash for each law and one for a turned grain. A pinned hash cannot show that no C library call is there, so the lint's `libm` rule refuses one in this module's engine code ([geometry](geometry.md#the-same-bytes-from-every-toolchain), roadmap T466); the module calls none and carries no marker.

**Testing.** `tools/dev.ps1 test -Filter fracture`. Benchmarks: `tools/dev.ps1 bench -Filter 'fracture.*'` (random blocks and a wall of brick, on one thread).

**Performance notes.** A content-build cost, not a frame's. A cell's corners are kept as three arrays of `f64` for the pass that settles sides, with the exact fractions apart; a cut reuses its scratch, so a cell in progress allocates nothing once warm. Finding neighbours looks at every other site once, so a break costs the square of its chunks in that one short loop: at the ceiling of 16,384 it would want a grid over the sites. Nothing has been measured.

## Capability contract (ADR-0027)

This is a capability: it was added without editing `core/`, `foundation/`, the render graph, the scheduler, or another capability, and it can be removed from the build the same way.

| Registration point | This capability | Status |
|---|---|---|
| Capabilities it requires | none | the physics case is compiled only where physics is |
| Component and event types | none | the law is a plain struct until the content-build step reads one |
| Tick scheduler entry | none | not needed: nothing ticks |
| Render-graph passes | none | not needed: `append_chunk_mesh` gives a mesh to whoever draws |
| Content-build derived step | not wired | above, "Not yet" |
| Protocol methods | none | not needed |
| Tunables | none | the ceilings are a build's options, and a refusal names the one passed |
| LOD policy | chunks have none | above, "LOD" |
| Determinism | `derived` | golden hashes pinned from MSVC; GCC and Clang owed |
| Zero cost when unused | nothing calls it, and the linker drops it | done |
| Tests and size table | `tests/`, `tests/size_table.cpp` | done |
| Bench | `bench/fracture_bench.cpp` | no figure recorded |
| Removal proof | `ENGINE_WITH_FRACTURE`, off in the minimal build | the minimal build is owed |

**Removing it.** `cmake --preset msvc-minimal` (or `-DENGINE_WITH_FRACTURE=OFF`) drops the module, its tests, and its bench; the module disappears from `build/<preset>/modules.json` and is listed there under `disabled_capabilities`. Everything else must still build and pass.
