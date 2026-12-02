# ADR-0084: The mixed tier: areas a scene declares, tiles woken and retired against the baked answer, one baked edge at every seam, and a stream drawn live only once it draws what the baked one did

- **Status:** Proposed
- **Date:** 2026-12-01
- **Plan references:** docs/plan/05-simulation.md §5.15 (the capability inventory's "Fluids and water surfaces"), docs/plan/11-performance-principles.md §11.10 (absent capabilities are free). Builds on [ADR-0080](0080-water-carries-a-state.md) (decisions 1, 3, 4, 10 and 11, and the owner's decisions 1, 3, 4 and 6 as taken), [ADR-0081](0081-a-frame-records-the-ticks-a-simulation-owes.md) (decisions 5, 8, 10 and 12) and [ADR-0010](0010-deterministic-sim-and-lod-contract.md) (tiers by an observer set with hysteresis; a tile's activation reconciled by a summary function).
- **Docs touched:** `docs/subsystems/water_state.md` ("The mixed tier, held to one forest stream (W194)"), `docs/adr/README.md`, `docs/roadmap.md` (W194, and W251 to W254 that build it)

## Context

ADR-0080 gave water three tiers as the game's setting (its fourth decision): baked, live, and mixed, where baked water is drawn everywhere and the state runs only in tiles something woke, each started from the baked answer and retired to it. It left the mixed tier's mechanics to roadmap W194, and one question open in the owner's fourth decision: the slope at which the equations' hydrostatic assumption fails, which had been reached only through search summaries. ADR-0081 then fixed how a state steps in a frame, and said two things this record has to meet: no read-back decides which tiles are awake (its tenth decision), and whether a tile has settled is ADR-0080's eleventh decision's hand-off, "to be designed with the tiers (W194)".

What is built (2026-12-01): one live domain a scene, a rectangle awake over its whole footprint (W191), its bed from the drawn ground (W211), open edges that copy the edge cell and count what leaves, a stream that ends at a wall entering as a source of its solved discharge, an open edge against a baked water handing it what crosses, counted, with nothing done with it (W223), and a grid body drawing the state (W192, R265). Nothing sleeps or wakes.

The case W194 is held to is the forest proof of concept's (its need 189 (d), 2026-12-01, on the owner's question whether its streams can go live): of its 539 channels, 86 % of the stations are steeper than 10 %, and the one stream that suits is 3.5 m wide, 0.2 to 0.5 m deep, carrying 0.10 m³/s at a Froude number of 0.1, a pool spilling towards it. Today it can go live only cut at the one domain's edges and refilled by source rectangles, and it loses its ripples, its white water, its wet banks and its wading inside the domain. Every number below about that stream, and the arithmetic behind it, is on [the design's section](../subsystems/water_state.md#the-mixed-tier-held-to-one-forest-stream-w194); a figure marked *derived* is that arithmetic, not a measurement.

## Decision

Proposed, for the owner to accept or return. What follows from records already accepted is stated first; the rest is a set of choices, each with what it costs and a recommendation. Nothing here is built.

**Following from accepted records, not a choice:**
- A tile wakes from the baked answer and retires to it (ADR-0080 decision 4); waking by observers is by distance with hysteresis, never the render camera; a scene that says nothing stays baked and a scene with no area pays nothing (ADR-0080 decisions 4 and 10, the owner's sixth).
- Gameplay reads the baked answer (the owner's first decision on ADR-0080, as taken). So **in the mixed tier the baked channel and body stay in the walker's and a game module's water queries everywhere**; only their drawing is replaced inside an awake tile. That keeps the forest stream's wading, which today's live domain loses by claiming its body.
- A save carries what ADR-0080's third decision for the owner says, and nothing about which tiles were awake: a load wakes them again from the baked answer, which is ADR-0010's summary function for a tile's activation.

**1. How a scene declares the mixed tier.**
- *(a)* **Areas, their water found.** The live block becomes a list of areas, each a rectangle on the world's grid with its cell class and the highest tier its author allows; inside one, a channel's live reach and a body's claim are found by the predicate the rule beside baked water already asks. Costs a schema change (the block's shape and the `LiveWater` and `Scene` versions, every fixture rewritten), and a load that walks the channels crossing each area. Nothing named can disagree with the picture.
- *(b)* A domain per water, named (`channel` and a range of stations). Explicit, but a second statement of what the geometry says, which breaks when a cook renames or re-stations a channel.
- *(c)* Every reach and body the rules allow, with no authoring. Nothing to write, but a scene cannot keep a reach baked, and a forest pays the load's walk over all 539 channels.

*Recommended*: (a). The forest stream is one rectangle round it and its pool, tier `Mixed`. The game's setting may lower an area's tier at run time, never raise it.

**2. Where steep stops being live** (the owner's fourth decision on ADR-0080, its number). Read on 2026-12-01 as far as two abstracts: the conventional two-dimensional equations are derived for slopes under about 10 % and depart substantially from a steep-slope form past about 20° (Costabile and Maranzoni 2026); the steep-slope form reduces to them on small slopes (Maranzoni and Tomirotti 2022). The error by slope is *derived*: 1 % in the bed's pressure and 0.5 % in the driving force at 10 %, 12 % and 6 % at 20°. A third source (Denlinger and O'Connell 2008) was not read.
- *(a)* **By the steady solve's classes: live under 0.03** (pool-riffle, plane-bed, dune-ripple); step-pool and cascade reaches baked, entering live pools as sources. Costs the reaches between 3 and 10 %, which the equations would hold but a 0.25 m grid resolves neither the steps nor the clasts of, and where roll waves begin past a Froude number of 1.5.
- *(b)* By slope alone, live under 0.10, the sources' own limit. More of a scene can go live; a step-pool reach is then drawn as a smooth sheet with its steps smeared over cells, which the baked answer draws better.
- *(c)* Under 20°, where the sources say the departure becomes substantial. Admits cascades, which a height field does not hold for other reasons than the pressure.

*Recommended*: (a), with 0.10 as a ceiling no setting passes. The forest stream (a slope of 1 × 10⁻⁵ to 5 × 10⁻⁴, *derived* by Manning) is live under all three.

**3. What decides that a tile has settled, and that water needs a sleeping tile.** Both read the state, which on the card is `derived` (ADR-0080 decision 11), and ADR-0081's tenth decision forbids a read-back deciding which tiles wake.
- *(a)* **A read-back declared `derived`, applied at a fixed tick.** Each awake tile's largest difference from the baked answer, and its seam rows' water, reduced on the card every 30 ticks, labelled with the tick T it describes and applied at tick T + 30. The awake set becomes `derived` (presentation only; nothing hashed reads it, and gameplay reads the baked answer anyway); on one device the bytes stay a function of the ticks unless a decision arrives late, which is counted beside a dropped tick and a refused wake (ADR-0081 decision 8). Costs a reduction pass and a few bytes a tile a read-back; supersedes ADR-0081's tenth decision's sentence "no read-back decides which tiles are awake" and ADR-0080's fourth decision's "which tiles are awake is the simulation's own state", both in the mixed tier only; and replays on two devices may wake different tiles.
- *(b)* The coarse `hashed` state (ADR-0081 decision 9, `water_live.coarse`) decides, run over every area at metre cells by the reference's arithmetic. Keeps both accepted sentences. Costs a CPU step every tick over every area whether or not a game asks to feel the water, at 6 to 8 million cells a second a thread (measured, a busy machine), and a coarse grid that does not hold a 3.5 m stream (three or four cells across it at 1 m).
- *(c)* No state read at all: wake by observers and events only, a neighbour of an unsettled tile woken by a time bound, a tile retired only beyond every observer. `hashed` and cheap; wakes more tiles than the water reaches and never retires one a walker stands near.

*Recommended*: (a). A front reaching a sleeping tile is then caught by a margin: at up to 4 m/s it crosses 4 m between the check that sees it and the wake, so the margin is 16 cells, and until the neighbour wakes, the seam is an outflow-only edge whose count is written into the woken tile's start, so no water stops at a line in sight (the owner's mark of 2026-11-29).

**4. What a live reach's ends and its seams are.** Today's open edge copies the cell, which lets a subcritical stream's level float at its outflow and brings water in from nothing where the flow points inward (W229).
- *(a)* **One baked edge, by the characteristics**: outside it the baked answer; a subcritical inflow imposes the station's discharge (shared by conveyance over the edge's wet cells, with its momentum), a subcritical outflow the station's level, a supercritical inflow both, a supercritical outflow nothing, a drop onto a steep baked reach critical depth; a dry bank is outflow-only. One sum an edge on the card (W228's). The same edge at a domain's end and at an awake tile's seam with a sleeping one. Costs three edge kinds in the reference, then the card, each held by a closed-form case.
- *(b)* Today's open edge and W223's source, kept. Nothing new to build; the forest stream's level drifts at its outflow by what the copied cell does, and the ledger counts it.
- *(c)* A relaxation band, the live cells nudged towards the baked answer over the last cells before an edge. Smooth to look at; a nudge is a term the equations do not have, which ADR-0080 forbids in the form everything else is held to.

*Recommended*: (a). The forest stream gets a flux edge of 0.10 m³/s upstream and a stage edge at its downstream station's level, or a critical edge of 0.044 m where its reach ends on a steep one.

**5. The bound a tile retires within.** W176's, |η_live − η_baked| ≤ max(0.05 E, 1 mm), with E the head the level answers to: over a crest, the head above the sill; in a stream, the station's depth over its bed (5 % of a stream's depth is 8.3 % of its discharge under Manning, of the order of W176's 7.5 % over a crest, *derived*). For the forest stream 10 to 25 mm, 5 to 12 % of its banks' median freeboard; the ledger's worst balance then 3.5 to 8.8 m³ a 100 m of reach. *The alternative* is a fixed millimetre bound, which a first-order step over a slope may never meet (the scheme's own error on the stream's bed is up to about 5 mm a 100 m, *derived*) and which then keeps tiles awake for nothing. *Recommended*: W176's form, judged by eye at a seam before any scene ships with it, and W199's mend before the stream's settle check is trusted.

**6. When a live stream is drawn where a baked one was.** The baked channel gives ripples at the solved speed, white water by the solved Froude number and wet banks; the live state gives none of them yet (R274, W193, R273 and W197).
- *(a)* **Not until the ripples, the white water and the wet banks are built**: until then a mixed area keeps a channel's reach baked, says so once at the load, and steps nothing there; bodies are not held back, since a still pool's look is what R265 already draws. Costs the forest stream's live picture until R271's stages land.
- *(b)* Drawn live now, behind a switch that is off, for the owner to judge with what it lacks. The losses the forest named, on screen.

*Recommended*: (a), with (b)'s switch for looking. A tile's surface is drawn as a grid body of its own; the baked channel's sheet inside an area is cut at the tile lines at the load, an instance a tile, hidden while its tile is awake, so the resolve gains no branch.

**7. The ledger's balance at a save.** Bounded by decision 5 and spent only into the picture (as a correction to the next tile that wakes downstream on the same link). *(a)* Dropped at a save, counted. *(b)* Saved as `derived` data a load may read for the picture. *Recommended*: (a); it is at most a minute or two of a small stream's flow.

## Consequences

If taken as recommended:
- A scene's live block is a list of areas; every fixture and proof of concept that writes the block is rewritten with it (no compatibility is kept: the tree's own fixtures and the proofs of concept are the only readers).
- The reference gains flux, stage, critical and outflow-only edges and one sum an edge before the card does; today's copying edge remains for a supercritical outflow only.
- The awake set in the mixed tier is `derived`; ADR-0081's tenth decision and ADR-0080's fourth decision read accordingly in that tier, and a late decision is a third counted exception to the same-bytes-at-any-frame-rate rule.
- The forest stream's live picture waits on R274, W193 and R273; its wading never leaves the baked queries.
- Forbidden from here on: a live reach on a step-pool or cascade reach; an edge that brings water in from nothing; a tile woken or retired by the render camera; a settle decision applied at a tick that depends on when a read-back arrived, uncounted; a baked channel drawn under a live one or a live one under a baked one.

## What it costs

From W191's and W212's measurements (the RTX 5090, `msvc-debug`, offscreen at 3840 × 2160, upper bounds): about 0.018 ms a frame fixed and 0.00023 ms a tile of step, 0.00034 ms a tile of the pool's live stage (*derived* from the measured points); 0.18 MB a 64² tile in today's form and 0.34 MB in the full state. A drawn body added 0.35 ms to the resolve on its measured path, following its pixels, not its tiles; the traced structures' rebuild is not measured. **The forest stream round a walker**: 9 to 26 tiles awake, about 0.024 ms of step and 0.01 ms of pool a frame, 1.6 to 8.8 MB; its cost is its pixels' shading against the baked channel's, under R271's budget, not measured. The reduction for decision 3 is a pass over the awake tiles every 30 ticks and a few bytes a tile read back. A scene with no area: nothing.

## Revisit when

- The owner, walking the forest stream, finds the seam or a retirement's step (up to the bound): decision 5's bound, or a presentation blend at the seam, is reopened.
- A second device shows the card's step is the same bytes everywhere (ADR-0080's revisit): decision 3's `derived` awake set can become `hashed`.
- A game asks to feel live water (ADR-0081 decision 9's coarse state is built): decision 3(b) costs nothing extra and may replace (a).
- A steep-slope form of the equations is read in full or built: decision 2's 0.03 and 0.10 are reopened with its numbers.
- A reach the steady solve classes under 0.03 settles where its stations do not stand and keeps tiles awake round every walker: the lift from the stations (laid on the cells by conveyance) is reopened before the bound.
