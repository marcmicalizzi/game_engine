# Tiles that wake and retire (W253)

Roadmap W253, under W194; [ADR-0083](../adr/0083-the-mixed-tier-wakes-tiles-against-the-baked-answer.md) decisions 3, 4, 5 and 7, [ADR-0081](../adr/0081-a-frame-records-the-ticks-a-simulation-owes.md) decisions 6, 11 and 12. The module is [water_live](../subsystems/water_live.md); the scheme is [water_state](../subsystems/water_state.md)'s. This page says what of the row is built, how, and why each piece has the shape it has; what is not built is at the end.

## What is built (2026-12-08): the reference's form

`water_live::TiledArea` (`systems/water_live/include/systems/water_live/tiles.h`) is the tiles in the reference's arithmetic, on the CPU, in double: the object the card's tiles will be held to tile by tile. It takes a domain as the host makes it (`domain_from_block`, or `mixed_domain` for a mixed area) and treats that domain's water at tick 0 as **the baked answer**: every tile wakes from it and retires to it. Nothing here opens a device, and nothing is drawn (W254).

**The tiles stand on the world's grid.** A tile is 64 cells a side (`k_tile_cells`), its corner at a multiple of 64 of the world's cells of the area's size, so two areas with the same cell meet tile line to tile line and a tile's place does not depend on where its area's corner is. An area whose corner is not a multiple of 64 cells has partial tiles along its low edges, and one whose size is not has them along its high edges (the generated stream of W252, 400 cells long, is six whole tiles and one of 16 cells). A corner that is not on the world's grid of its own cells is refused with a sentence.

**Pages are made at a tile's first wake and kept** (ADR-0081 decision 11). A tile's pages here are its three planes of doubles (depth and the two momenta, 96 KiB at 64²); they are kept after it retires, so a tile that wakes again makes nothing. The card's form will hold, per tile, what `DeviceStep` holds per cell today: two copies of four float planes, the bed, Manning's n and the source, and a 32-byte record per 16 × 16 workgroup, **180,736 bytes a tile** (`TiledArea::card_tile_bytes`, held by a case). That is the figure ADR-0083 put at 0.18 MB. **The worst case a scene can reach** is every tile of every live or mixed area awake: the generated stream's seven tiles are 1.27 MB on the card; an area of a kilometre a side at 0.25 m cells would be 3,969 tiles and 717 MB, which is why ADR-0081 decision 12 has a host print a domain's worst case at load and refuse a domain past what the module may hold (not built: the card's form builds it).

## The step over the awake tiles

**Every awake tile takes the same length a sub-step**, the one a single `water_state::Solver` over the awake cells would take: the fastest |u| + c and |v| + c over every awake cell, by the reference's own velocity rule and in its own arithmetic, so that the length is a function of the state and not of how it is cut. Each tile is stepped by a `Solver` over its own cells and a one-cell **halo** on each side that faces an awake tile; the halo holds the neighbour's cells as they stood before the sub-step, so the face between a tile's edge cell and its neighbour's is computed by both tiles from the same arguments in the same order, which is the reference's gather and gives one flux on both sides of the seam. After every awake tile has stepped, each tile's own cells are written back into its pages; a halo's own update is thrown away. **So with every tile awake the tiles are one grid over the area, to the bit** (a case: nine tiles cut at the area's edges, a dam's front crossing two seams, rain on a strip across four tiles, 90 ticks). That is a property and not a hash: W199's change to the reconstruction at a face moves both sides of it together.

A tile's baked edges (flux, stage, critical) have ghosts whose speeds enter that tile's own limit and may make it shorter than the cells' length: the sub-step is then taken again by every tile at the shorter length, from the pages, which nothing has written yet (`TileAccount::retries` counts it). A halo's corner over a sleeping diagonal tile is still and dry, since no cell of the tile reads it and a fast corner would only shorten the step.

**What the halo costs the first order only.** A one-cell halo is the whole stencil of a first-order face. A second-order reconstruction (W199's row proposes it) reads two cells either side of a face and needs a halo of two.

## Seams

**A side of a tile is one of three things**, decided by one function, `TiledArea::tile_edges` (the one W305's list replaces):

- **On the area's own edge**: the area's kind. A flux edge's discharge is shared by tiles as the baked answer shares it, by the normal discharge across each tile's own cells of that edge; a tile whose part of a flux edge is dry by the baked answer takes an outflow-only edge there. A stage edge's level is the area's, over the area's datum.
- **Facing an awake tile**: a halo, and the account reads nothing of the halo's outer wall.
- **Facing a sleeping tile**: W251's edge with the baked answer outside it (ADR-0083 decision 4), chosen from the baked answer along the tile's own cells of that side: outflow-only where it is dry there; a flux edge of the baked discharge where it runs in; a stage edge at the mean baked level of the wet cells where it runs out subcritical; the copying edge where it runs out supercritical (a Froude number over 1 at any wet cell). One kind a side, until W305. A case holds the generated stream's tiles to it: the head tile takes the area's flux edge whole (0.10 m³/s to 1e-9), a tile in the run takes a flux edge of the same discharge at its upstream seam and a stage edge at its downstream one, and its seam with an awake neighbour becomes a halo.

**What one kind a side gets wrong, and where the list goes.** A side's kind covers the halo's two end cells too where the perpendicular sides face awake tiles: those are the neighbour's cells, stepped there under that tile's own edge. So where an awake tile's corner cell is wet against a sleeping seam that is not a wall, what crosses that seam at the corner is counted by both tiles, and a flux edge's share is spread over the halo's end cell as well as the tile's own. W305 gives a kind per border cell as a run-length list a side: `tile_edges` then hands the halo's end cells a wall and the tile's own cells their kinds, and the account is exact everywhere. Nothing else changes when it lands (the code names W305 at the place).

## Waking and retiring

A tick (`TiledArea::tick`) does, in this order: the decisions due at it; the events; the observers; the step over the tick's length; and, at a tick that is a multiple of 30 (`k_check_ticks`), the reduction.

- **An event wakes every tile its rectangle touches, at its own tick**, before that tick's first sub-step (ADR-0081 decision 6's apply at the tick's boundary, in the reference).
- **An observer** (`TileObserver`, a world position: engine-view's walker's body; never the camera) **wakes a tile within `wake_m` of its rectangle and holds it within `wake_m + hysteresis_m`** (64 m and 16 m by default: the design's assumed range, which W195 sets). A tile an observer woke retires, settled or not, the tick no observer holds it ("or, unsettled, beyond every observer"); a tile woken by an event or a need is not retired by the observers' absence, since a host with no observer (a flight, an offscreen run) would otherwise retire everything at once. A held tile never retires.
- **The reduction** reads every awake tile at the tick T it runs and queues what it finds, labelled T + 30, applied at the start of tick T + 30 (ADR-0083 decision 3, as accepted): a **need** where a cell within the margin of a seam holds water over the baked answer by more than the bound (the sleeping neighbour wakes, counted under `need`; an awake neighbour so needed does not settle at that check); and a **settle** where every cell wet live or baked has stood within the bound at two checks at least a crossing apart (the tile's longer side at its fastest wave, live or baked, in ticks at that tick's rate; at least the period). A settle decision applied to a tile that an observer now holds is dropped.
- **The bound** is W176's carried to a stream (decision 5): |η_live − η_baked| ≤ max(0.05 E, 1 mm), E the baked depth over the cell's bed.
- **The margin is 16 cells times the world rate** (`k_need_margin_cells`, at most the tile): of the two forms the acceptance of ADR-0083 left to this row (the margin times the rate, or the checks spaced in state time), this one keeps every decision on the tick grid the card reads back on. A front at up to 4 m/s crosses at most 4 m between entering the band and the wake two periods later at a rate of 1.

**What a retiring tile held over the baked answer is counted**, in the area's account (`TileAccount::balance_m3`, live less baked): the ledger's balance ADR-0083 decision 7 spends as a correction to the next tile that wakes downstream on the same link (not built) and drops at a save, counted (not built). The account closes over wakes and retirements: what the awake tiles hold is what the wakes laid, less what retirements took, plus the sources, less what left through the area's edges and through seams with sleeping tiles, to the rounding.

## The cases

`systems/water_live/tests/tiles_tests.cpp`, no device, each a property:

- every tile awake is one grid over the area to the bit, the account closing to 1e-12 and nothing retried;
- a dam's front nearing a sleeping tile wakes it by need at a check's tick plus the period, nothing measurable crossed the seam into nothing before the wake, and the water runs on past the seam;
- a mound on a lake retires its tiles settled, and the mound is what left through the seam plus the balance, to the rounding;
- a walker's ring wakes, holds and retires the generated stream's tiles by distance, the pages kept for the second wake;
- the seams' kinds on the generated stream, and its tile in the run woken alone from the baked answer standing within the bound and retiring settled with the stream passing through it.

## Not yet built

- **The card's form** (the row's step (e)): the tile table on the card, the pages by tag grown in `LiveWater::prepare`, the reduction's pass every 30 ticks read back labelled with its tick and applied at T + 30 (a decision that arrives late applied when it does and counted beside a dropped tick and a refused wake), and the card held to this reference tile by tile; with it, ADR-0081 decision 6's apply pass (a tick's wakes written at its own boundary on the card).
- engine-view's walker as the observer, and the host's line that says a scene's worst case at load.
- A woken tile starting from what its seam counted while it slept, the balance spent downstream, the save's rules (decision 7 and ADR-0080's third and eighth decisions: a stale reach's tiles kept awake or frozen and saved).
- A kind per border cell (W305), which removes the corner's double count above.
