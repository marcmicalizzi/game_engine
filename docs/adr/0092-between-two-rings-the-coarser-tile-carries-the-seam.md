# ADR-0092: Between two rings, the coarser tile carries the seam

- **Status:** Proposed
- **Date:** 2026-12-22
- **Supersedes:** the part of [ADR-0050](0050-the-ground-is-drawn-from-the-worlds-tiles.md)'s decision 3 headed "Two levels", between two of the world's rings. Between a ring and a far level, and between two far levels, that part stands.
- **Plan references:** docs/plan/04-renderer.md §4.3 (terrain, deformed clusters), §4.9 (streaming and residency); docs/plan/11-performance-principles.md; roadmap W20
- **Docs touched:** [renderer](../subsystems/renderer.md#the-ground-from-the-worlds-tiles), [the seam's two sides](../experiments/terrain-tile-seams.md), `docs/roadmap.md` (W20)

## Context

A world tile is a mesh with a cluster DAG, and its border must meet its neighbours' without a crack. ADR-0050 gave the border between two levels to the finer tile: it drops the edge vertices the coarser lattice does not have. The mesh of a tile is therefore a function of its coarser neighbours' levels, and a tile is built again when one of them changes.

That is the wrong tile to build again. A tile of 256 cells has 131,072 triangles and its neighbour of 64 has 8,192, and a camera crossing one tile's border changes the ring of tiles on two sides of it. On a forest world's walk (T137, 2026-11-14) a crossing that brings one tile into the innermost ring was seen to build four to six tiles of that ring, 14 to 27 MB of them ([what a frame waits for](../subsystems/renderer.md#what-a-frame-waits-for)); one of them is new. [What the change should save, derived, and what is still to be measured](../experiments/terrain-tile-seams.md#what-it-should-save-derived), is on the experiment's page.

## Decision

1. **Between two rings the finer tile keeps its whole edge, and the coarser tile meets it.** Each of the coarser tile's edge cells is split at the finer tile's vertices into a fan from the cell's opposite corner. The two tiles have the same vertices along the edge, and no vertex of one lies inside an edge of the other.
2. **Every vertex on that edge is drawn from the finer level**, by the naming ADR-0050 already has: the coarser tile's rest normals along it name the finer level, whose lattice holds every one of the points. **A corner with only rings round it is drawn from the finest of the four tiles**, since a finer tile no longer knows of a coarser one.
3. **A corner with a far level among its four is drawn from the coarsest, and a far level's border is ADR-0050's.** A far level's heights are filtered to its own spacing, and it has none of the ring's points to draw.
4. **A tile's key hashes its finer rings' neighbours, and no coarser ring's.** So a tile is built when it enters a ring and when a finer tile beside it changes, never for a coarser ring's.
5. **The levels a tile may have to meet are fixed when the set is built**: for each ring, the finest ring whose tile can stand beside its own while the world is in step with the camera, which is the ring inside it unless that ring is thinner than a tile. A pair outside that, which a budget behind the camera can make, falls back to ADR-0050's rule on both sides. A slot is sized for a tile with fans on all four edges.
6. **A fan keeps the heights it was built from**, and the finer level's padding is measured against them too. Those points are drawn from the finer level's field, and are on none of the coarser tile's own lattice.
7. **It is behind `renderer.terrain.seam_coarse_side`, off**, read when the tiles are described. Off, every key and every byte is ADR-0050's.

## Consequences

- A camera's crossing should build one tile of the innermost ring where it built four to six, and more of the cheap ones. How much a frame's wait falls by is a flight's to say.
- The finer tiles' edges draw more triangles than they did, and the coarser ones' edge cells too: all of them locked at every level of the DAG, so they are there at a distance as well.
- The rebuild that brings a new tile into the innermost ring still builds that tile, and its time is the longest there is; this changes how many are built, not the dearest one.
- A coarser tile with fans holds two or more finer strips of heights beside its own.
- Two rules live side by side, the ring's and the far level's, and a corner's level is decided by which of them its four tiles fall under.

## Alternatives considered

- **The seam collapsed on the card from the neighbours' levels**, so that no mesh depends on a neighbour. The pool can move a vertex, but the vertex keeps the UV it was built with, so the texture smears along every border unless every resolve module takes the ground's UV from its position; and a coarse level of the DAG, whose triangles no longer have the edge's cells, could fold when its border moves.
- **A tile cut into a core and a border strip**, only the strip built again. The core's edge is a second locked ring at every level of the DAG, so every tile draws more clusters in every frame, for ever, to save building.
- **Keeping a rebuilt tile's heights** and asking for them no more. On the desert's flight the heights were 45 of 222 ms of a rebuild's CPU time ([the far ground](../experiments/far-ground-2026-10-03.md), 2026-10-03), so it saves that at most, and little of it is left once the dear tiles are not rebuilt.
- **Sizing every slot for the finest ring**, so that no pair falls back. A slot's clusters are pairs the cull visits in every frame whether a tile fills them or not, and the pair it would serve is a passing one.

## Revisit when

- The bench of one tile's parts shows a large tile costing less than four times its coarser neighbour: then there is nothing here to win.
- A flight with the switch on shows the summed wait falling by less than a third, or the visible pairs rising by more than one in a hundred.
- A tile's cluster DAG is built on the card, or a tile stops being a mesh: a seam then costs what the new form says it does.
