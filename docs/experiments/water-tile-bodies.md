# A tile's live body, and the switch for looking (W335, 2026-12-10)

Roadmap W335 is W254's first stage, its steps (a) and (b) as [live-water-chain](live-water-chain.md) cut them: a tile's surface drawn as a grid body of its own, placed by the host as the tile wakes and taken away as it retires, and [ADR-0083](../adr/0083-the-mixed-tier-wakes-tiles-against-the-baked-answer.md) decision 6(b)'s switch, off, that steps and draws a mixed area's reach live anyway for the owner to look. It stands on W253's tiles as the tree holds them on 2026-12-10: the reference's form (`water_live::TiledArea`, [water-tiles](water-tiles.md)), stepped on the host in double. The card's form of the tiles, the channel's sheets cut at the tile lines (W254 (c)), the forest measured (W254 (d)) and the owner's walk (W254 (e)) are not here.

## What decision 6 allows, and the switch's rule without the cut

Decision 6 recommends (a), a mixed area's reach kept baked until its ripples, white water and wet banks are built, "with (b)'s switch for looking", and says how the live water is drawn where the baked one was: "A tile's surface is drawn as a grid body of its own; the baked channel's sheet inside an area is cut at the tile lines at the load, an instance a tile, hidden while its tile is awake, so the resolve gains no branch." Its consequences forbid "a baked channel drawn under a live one or a live one under a baked one". Without the cut (W254 (c), which touches the GPU scene) there were three readings of what the switch draws:

1. **The baked sheet of an awake tile hidden whole.** A channel's sheet is one instance; hiding the part of it over one tile is the cut itself, and hiding the whole instance while any tile is awake is reading 3 for a single channel. It needs an instance hidden at run time, a line in the GPU scene.
2. **The baked sheet drawn under the live body.** Two waters a few millimetres apart at an awake tile (the tile starts from the baked answer and retires within 10 to 25 mm of it on the forest stream): the one thing the consequences forbid.
3. **The area's baked channel surface not drawn at all while the switch is on.** No water drawn twice anywhere, and nothing in the GPU scene: the scene's reader places no instance of a channel that runs into a mixed area when the host says it looks, and keeps its mesh's description, which is what the walker's wading and a game module's `water_at` read.

**The switch's rule is reading 3.** Decision 6 does not settle the case without the cut; reading 3 is the one that never draws a water twice and needs no line in the GPU scene, and the choice is this row's, not the decision's. What it costs, said once at the load: a sleeping tile's stretch of the reach draws no water at all while the switch is on, and a channel that runs on past the area is not drawn past it either (its sheet is one instance). W254 (c) replaces the rule: with the sheet cut at the tile lines, only an awake tile's piece is hidden.

## The switch

`water_live.mixed.look`, a `tunables::Bool`, **off by default**, read once at the load (engine-view adds no flag: `--tunable water_live.mixed.look=true`). With it off nothing in this page runs and a mixed area is carried baked exactly as before: the summary's `tier` `mixed` with `baked_because`, the one line at the load, and the same bytes in a capture as a scene with no area at all. With it on, in a build with the capability, for the area whose tier is `Mixed`:

- the area's first live reach (`mixed_reaches`, `mixed_domain`, W252 and W306) is the domain, tiled by `TiledArea` 64 cells a side on the world's grid, every tile asleep at tick 0, its baked answer the stations' laid on the cells;
- the tiles tick on the world's 60 Hz ticks as a live domain's scheduler would (one tick a frame offscreen and in a flight, a session's ticks in a window or a replay), the tick's length 1/60 s times the world rate;
- **who wakes a tile** (ADR-0081 decision 5, ADR-0083 decision 3): in a walking session the walker's feet, the one observer, by distance with hysteresis (W253's 64 m and 16 m); in a run with no walker (offscreen, a flight, a flying session) the switch itself stands an observer at the centre of each of the domain's tiles, which wakes and holds the reach whole, so it can be looked at from the air. Never the render camera, and never a read-back;
- each awake tile is drawn by **its grid body**: one of the scene's grid bodies (W192's `shape.grid`) whose grid is the tile's square, 64 × 64 cells of the area's cell at the tile's corner on the world's grid, its corner's height the area's datum. The host matches them at the load, makes each one's bed and a copy of its depths a frame slot in host-visible memory, and in the frame step points the body at them while its tile is awake and back at the GPU scene's zero buffer (parked under the ground, W192) while it sleeps. A tile with no body is counted and said once. A scene authors the bodies; its level is the datum, under the ground, so the body answers dry to the walker and to a game module;
- what it lacks, said once at the load: its ripples (R274), white water (W193) and the ground's store (W197; R273's thin water as wet ground it has, since every body is a grid body); the reference's tiles stepped on the host in double, not the card (W253's card form); and reading 3 above.

## Bodies, bounds and records

**A body a tile, made at the load.** Every body the switch can draw is a scene's grid body, so the GPU scene's records and instances are made with the scene and nothing is placed or grown in a frame: a wake binds a body, a retirement parks it. The host's storage is made at the load too: per matched body a bed of 64² floats and one depth copy a frame slot (`renderer::k_joint_slots`, three), 16 KiB each, 64 KiB a body. A frame writes the depths of each awake tile's body into the slot it records (4,096 floats from the tile's pages) and names the source; it allocates nothing.

**Bounds from the tile's levels.** A grid body's instance bounds are the GPU scene's (W192: from its parked rest pose to two metres over its highest bank, `make_water_live`). The host computes each tile's range of levels from its baked answer at the load (the lowest and highest bed plus depth over its wet cells, a world height) and reports it beside the body; moving an instance's bounds at run time would be a line in the GPU scene, which this row does not write.

**Records.** Every grid body of a scene is one of R273's records, awake or parked, so the records R273's loop meets on a scene with the switch's bodies are its tiles that have bodies: the fixture's, below. Its resolve's cost by count of bodies is under "What it costs".

## Held by

- `systems/water_live/tests/tile_bodies_tests.cpp` (no device): a walker crosses tile lines both ways over a lake on a row of tiles, and at every tick a body is drawn for each awake tile and for no other, at its tile's square, appearing at the wake and leaving at the retirement; the area's account closes over the wakes and retirements as W253's cases hold it (a bound from the rounding, never a hash); bodies that are no tile's square are left alone and a tile with no body counted; the depths a body is handed are the area's at its cells and zero outside it.
- `apps/engine_view/tests/live_water_look_tests.cpp` (end to end, on the committed fixture `content/test-scenes/live-water-mixed`): with the switch off the summary says `mixed` and `baked_because` and a capture is the same bytes as the scene with no area; with it on the mixed path runs live, says what it lacks once, and every frame's drawn bodies equal its awake tiles; the walker's and a game module's water at points along the channel, read from the scene as the reader leaves it, are the same with the switch on and off.

## What it costs

Not yet measured (the row's runs).
