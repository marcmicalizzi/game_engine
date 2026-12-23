# The live water's chain to the forest's stream, read from the code (W314, 2026-12-08)

The owner asked on 2026-12-07 to have the forest's water "switched" soon: its one gentle stream drawn live where the baked one is today ([the mixed tier](../subsystems/water_state.md#the-mixed-tier-held-to-one-forest-stream-w194), [ADR-0083](../adr/0083-the-mixed-tier-wakes-tiles-against-the-baked-answer.md)). On 2026-12-07, while W252 was built, the chain was found to be longer than its rows say. This page reads it from the tree at `bf577905c` (2026-12-08), row by row: what each row's text promises, what the tree holds (files, cases by name, what a host calls), what is left as steps sized as the roadmap sizes them (`S` hours, `M` a day, `L` several agents), what each step needs first and what it can be built beside. It ends with an order. Nothing was built or run for it.

**What "holds" means here.** A file and a case opened at `bf577905c`, or a call site in a host; "not built" means a search of the tree for the thing's names found nothing, and the search is named. Where a row's status and the tree disagree, the tree is taken and the difference said. What reading could not settle is marked *not settled*.

**Five of the rows were under way on 2026-12-08 under their own ids** (W199, W253, R273, W305, and W306 with W312). For them this page says what the tree held before that work; their roadmap lines are their own. The other six (W191, W192, W193, W195, W254, R274) have their statuses brought to the tree on the [roadmap](../roadmap.md) the same day.

## The chain in one paragraph

A live stream in the forest is drawn by W254, which ADR-0083's sixth decision holds back until the live water draws what the baked channel does, naming the rows that give it: "the live state gives none of them yet (R274, W193, R273 and W197)". Its ripples are R274's and its white water W193's; its wet banks take two rows, R273's film drawn where the state stands thin and W197's store, the ground the water has wetted and that drains after it ("a bank's dark margin as consequences of the store filling and draining at its soil's rate", W197's text). W254 also needs tiles that wake (W253), whose text "Needs ADR-0081 decision 6's apply pass", which W191's first stage left. One link no row names was found: **the card carries no scalar and computes no dissipation** (the reference does both), so W193 starts with a card stage of M before its foam; the card holds no ground's store either, which W197's drawing reads first. And **second order in space, in the reference and then on the card, is the second half of W199's own text** ("Then second order in space on the same cases, before W192's picture is judged. The card's step follows both"), not built, as its status says; ADR-0080's ninth decision, accepted, confirms that order ("the reference mended at a bed step and taken to second order (both W199) before the first picture is judged"), so W193's picture, and with it W254's, waits on it. Everything the owner can see in the forest waits on W254; until then a mixed area is checked and carried baked (`apps/engine_view/live_water_view.cpp`, `live_water_load`, where the tier is `Mixed`).

## Row by row

### W191: the state in a running scene

**Promises.** A domain tiled from the start; ADR-0081 decision 6's queue the card walks (begin, apply and prime passes, shared sub-step slots, the current copy a word on the card); events on the world clock after tick 0; the walker's wakes; engine-host's `render.*` session; the worst-case tiles printed at load and a memory cap (decision 12); a live scene among `engine_view.frame_loop`'s flights; decision 15's case holding the scheduler's tick to the animated world's.

**Holds.** `systems/water_live/include/systems/water_live/live_water.h`: `LiveWater` (`create`, `install`, `prepare`, `record`, `commit`, `reader`, `finish`, `restart`, `read_volume`, `read_account`), `OwedTicks` of `k_owed_capacity` = 64 records (ADR-0081 asks the host's list for 128 beside a card queue of 64; this stage has no card queue, so its one list is 64), `k_freeze_lag_ticks` = 15, `k_fastest_world_rate` = 4. Each tick is recorded whole with four slots of its own (`DeviceStep::record_ticks`). The step's module, `systems/water_live/shaders/water_step.slang`, has six entries: `prime_main`, `edges_main`, `dt_main`, `update_main`, `faces_x_main`, `faces_y_main`; there is no begin or apply pass. The host: engine-view's `live_water_load`, `live_water_frame`, `live_water_attach`, `live_water_flight` and `live_water_end` (`apps/engine_view/live_water_view.cpp`), called from both loops of `main.cpp`; the scheduler is made only for a live domain the device accepted. Cases: `live_water_device_tests.cpp` (eight, among them "a live domain's ticks give the reference's state", "the same ticks give the same bytes twice and at two frame rates", "a frame owing more than a quarter second drops the rest and counts it", "a steady frame's record and commit allocate nothing"), `live_water_tests.cpp` (fourteen, the block, the freeze, the tick's length, the tick system), and engine-view's `live_water_view_tests.cpp` (nine, among them "every repeat of a timed flight steps the same water from its load" and "a replayed session steps the live domain on the world's 60 Hz ticks"). W211's bed from the drawn ground, open edges and sources, and W223's rule beside baked water, landed since the first stage and are in the same files.

**Not built** (searched): no `tile`, `wake`, `awake` or `observer` in `systems/water_live` but a comment and a refusal in `mixed_area` naming W253; no event type in `live_water.h`; no `worst` in `live_water.cpp` or the host; no live scene in `apps/engine_view/tests/frame_loop_tests.cpp`; no `SimWorld` or animated world in `live_water_view_tests.cpp` (the page's own "the case holding the two counts equal is not written" stands); nothing of the live water in `apps/engine_host`.

**Left.**
- (a) The apply pass at a tick's boundary: M. Needs nothing. W253's text "Needs ADR-0081 decision 6's apply pass", as far as tiles need it.
- (b) Events after tick 0 (a source's rate, a dam, a changed bed) on the apply pass, with the event arena: M. Needs (a). Beside W193 and R274.
- (c) The worst-case tiles printed at load and the cap: S. Needs W253's tile count.
- (d) A live scene among `engine_view.frame_loop`'s flights, and decision 15's case: S, routine. Needs nothing; the fixture `content/test-scenes/live-water` exists. Beside anything that does not edit engine-view's tests of the same file.
- (e) engine-host's `render.*` session makes the scheduler and steps a live domain: M. Needs nothing; beside anything outside `apps/engine_host`.
- (f) Past four times the world rate a domain starts again as a waking tile does when the rate falls back (decision 7); today such a tick carries no length (`k_fastest_world_rate`), so the state stands and resumes where it stood: S. Needs a baked start; W252's lift from the stations is one for a mixed reach, and a `Live` area has only its load state.
- (g) The idle slots' cost apart from the step's: S, a measurement. Needs (a), which changes what an idle slot costs.

### W192: drawing reads the state

**Promises.** An awake tile's surface from the state each tick in the deformed-vertex pool, its bounds from the tile's range of levels, the traced structures from the same positions, the shore per pixel where the level meets the bed, the resolve reading the tile's bed and level; a pond that fills and a dam that spills judged by the owner.

**Holds.** `domain/gfx/include/domain/gfx/water_live_grid.h` (`gfx::WaterLiveGrid`, 64 bytes, in `domain/gfx/tests/size_table.cpp`), its one mirror and the lifting in `domain/gfx/shaders/deform.slang` (`live_cell_level`, `live_water_vertex`), the GPU scene's per-body records (`water_live_count`, `water_live_grid`, `set_water_live_source`, `set_water_live_reads` in `systems/renderer/include/systems/renderer/gpu_scene.h`), the resolve's live arm (`k_material_water_live`, bit 18). Cases: the live body's in `domain/gfx/tests/deform_tests.cpp`, `water_shading_tests.cpp`'s live body, engine-view's "a water body drawn from a live domain moves with its state" and "a live grid body draws at its finest level at the default --lod" (W226). The host matches the grid body to the domain by its corner, cells and cell (`live_water_load`). A grid body is at most 256 × 256 cells (65,536 vertices, `k_max_vertices` in `systems/water`'s `water.h`), so a 64² tile fits one.

**Differs from its text.** The resolve does not read the tile's bed and level: its live arm samples the body's depth map of the drawn ground at load, lifted by the pixel's height over the level (`domain/gfx/shaders/visibility_resolve.slang`, `if (live) map.lift = local.y`), or, where the body has no map, the vertex's depth plus the pixel's height, which is R265's open mend and R273's first part. The row's open item on the stored frame-step reads stands as written: `GpuScene::water_live_reads(graph)` answers only for the graph it was given.

**Left.**
- (a) The resolve's reads of the state's depth and bed: under R273 on 2026-12-08.
- (b) Bounds a tile from its range of levels, and a body a tile: M. Needs W253; it is W254's first stage, below.
- (c) The pool pass's time on a scene with no live body, before and after: S, a measurement. Needs nothing.
- (d) The KHR fallback held for a live body: S. Needs nothing; beside anything.
- (e) The owner's judgement of a pond and a dam: needs W199's second order by ADR-0080 decision 9.

### W193: the foam as a consequence

**Promises.** A carried scalar fed by the energy lost at a bore or a jump, gated by the speed that entrains air, carried and fading, drawn under the lace; the closed forms switched off one by one inside an awake tile, each with a pair.

**Holds.** The reference has both halves of the source: carried quantities (`water_state::Config::carried`, held by "water_state: a carried concentration makes no new extremum") and the dissipation (held by "water_state: a bore's dissipation is the jump's head loss times the flux through it"), both in `domain/water_state/tests/water_state_tests.cpp`. **The card had neither** when this was read: `water_step.slang` named no carried plane and no dissipation. (a) and (b) below were written on 2026-12-22; the reference's half ran on 2026-12-23 and the card's cases are green on a card the same day ([water_live](../subsystems/water_live.md), "Carried quantities"; [water_state](../subsystems/water_state.md), "A front, and the foam it makes"); nothing draws the foam.

**Left.**
- (a) The card's carried planes and per-cell dissipation, held to the reference's two cases: M. Needs nothing in the reference; it edits `water_step.slang`, so it is built when no other row holds that file's hunks. Its memory is stated per cell when it lands.
- (b) The foam's source (the scheme's own jump, gated by the surface-rise criterion, ADR-0080 decision 9 as accepted; that gate keeps a standing jump dark, so a second term for one is written beside it, off unless asked for and proposed as [ADR-0091](../adr/0091-a-standing-jump-feeds-the-foam.md)), its decay and the entrainment gate, in the reference first and the card after: M. Needs (a) for the card half.
- (c) The foam drawn for a live body: M. Needs R273's and R274's edits of the water modules merged (the files the resolve includes), and W199's second order before it is judged.
- (d) The closed forms off inside an awake tile, a pair each: S each. Needs W254.

### W195: tiles by distance, nested two to one

**Promises.** Whole tiles asleep or awake by need and distance; a far tile at twice the cell receiving the fine side's summed fluxes; the live range and memory by card; the state's lines in the frame budgets.

**Holds.** Nothing: no tile in the tree (above), and `content/budgets/frame-budgets.json` names no water line.

**Left.**
- (a) The walker's range (ADR-0083 assumes 64 m: 9 to 26 tiles round the forest stream) and the memory by card: S, design. Needs W253's tiles counted on the generated stream.
- (b) Nested tiles two to one: L. Needs W253 and a coarse face's flux sum in the reference first.
- (c) The step's line in the frame budgets, set on a live scene at native resolution: S. Needs (d) of W191 and a gate's measurement; no limit moves without the gate's rule.

### W199: moving water over a bed that steps (under way on 2026-12-08)

**Held at `bf577905c`.** The reference's hydrostatic reconstruction with W260's film push (`domain/water_state/src/water_state.cpp`), the same on the card. The bump cases report and do not assert: in `moving_water_tests.cpp` "a subcritical flow over a bump keeps its discharge and its head", the subcritical and transcritical ones carry `(void)k_bump_steady_bound` ("not yet asserted"), the one with a shock `(void)k_shock_smooth_bound` (only its shock's place is asserted), and the supercritical sill `(void)k_sill_steady_bound`. Held: "a lake at rest beside dry islands, perturbed by a hair, stays at rest" and "a lake at rest beside an emerged bump stays at rest"; the graded hollow and the vertical wall in `hollow_tests.cpp` (the wall reported). The row's status matches the tree. **Left after the first order**: second order in space, in the reference and then on the card, the second half of the row's own text and not built (its status says so): L. ADR-0080 decision 9 confirms the order the row gives, before any live picture is judged.

### W253: tiles that wake and retire (under way on 2026-12-08)

**Held at `bf577905c`.** Nothing of tiles: engine-view runs one area awake whole and refuses two areas that are not baked (`live_water_load`: "this build runs one area, awake whole (W253)"), and `mixed_domain` refuses two reaches ("this build makes one reach an area, awake whole (W253 tiles it)", `systems/water_live/src/mixed_area.cpp`). W252's lift from the stations (`mixed_domain`, `MixedStart`) is the start a waking tile needs. **Who wakes a tile in engine-view** (ADR-0081 decision 5, W253's text): the walker's body is the one observer, in a walking session with its physics; a flight, an offscreen run and a flying session have none, and there only events, the scene's authored wakes at tick 0 and need from an awake neighbour wake a tile. So to look at a live tile from the air the scene authors a wake or W254 (b)'s switch wakes the reach, and a ring of tiles round a walker needs the walk. Its retirement by settling, once built, is trusted on the stream only after W199's mend (ADR-0083 decision 5).

### W254: the forest's stream drawn live (nothing built)

**Holds.** The refusal it lifts: a mixed area is checked (`check_mixed_area`) and carried baked with `water_live::k_mixed_kept_baked`, said once on stderr and in the summary's `tier` `mixed` with `baked_because` (`live_water_view.cpp`). No case of engine-view holds that path yet, and none drives `LiveWater::create` or `restart` with a start's momentum or edge values (both W312's). `mixed_domain` is called only by its two cases (`mixed_area_tests.cpp`, `mixed_area_device_tests.cpp`), never by a host.

**Left.**
- (a) A tile's grid body placed by the host as the tile wakes, its bounds from the tile's levels: M. Needs W253.
- (b) Decision 6(b)'s switch, off, that steps and draws a mixed reach live anyway for the owner to look: S. Needs (a); a tunable, since engine-view adds no flag.
- (c) The channel's sheets cut at the tile lines at the load, an instance a tile, hidden while it is awake: M. Needs W253's tile grid; it touches the GPU scene, a hub at its ceiling.
- (d) The forest measured by tiles awake round a walker at the owner's settings, with watts: M. Needs (a) to (c), R273, R274, W193 and W197, and the forest window. R273's check of each live body's rectangle from every ground pixel grows with a body a tile (9 to 26 round the walker): *not settled* whether R273's loop over records stays inside its 0.10 ms at that count; it is measured here.
- (e) The owner walks the stream: decision 5's bound at a seam judged by eye.

The forest's scene itself is outside the tree: it writes `live_water` as version 15's single object (W313), and it would name a `Mixed` area round the stream in its own session.

### R273: thin live water drawn as wet ground (under way on 2026-12-08)

**Held at `bf577905c`.** The resolve's live arm lifts the drawn ground's map (above, W192); R277's foreshortened sun landed (2026-11-30); `gfx::WaterLiveGrid` already carries the state's and the bed's addresses on the card. Nothing reads the state's depth on a ground pixel.

### W197: the ground's store, drawn

**Promises.** "The water a bed has taken as the cause of wet ground: the wet sand's drain and a bank's dark margin as consequences of the store filling and draining at its soil's rate, and a stream that loses water to a dry bed until the bed is full" (open, M, needs W192). It is one of the four rows ADR-0083's sixth decision names, and R273's text keeps "one wetness with the baked band, the swash and W197's store", so R273 alone does not answer the decision's wet banks: a film is drawn where water stands, a store where it stood.

**Holds.** The reference's store, by Green and Ampt's rate (`domain/water_state/include/domain/water_state/water_state.h`), held by "water_state: the ground takes ponded water at Green and Ampt's rate until it is full" in `water_state_tests.cpp`. The card holds none: `water_step.slang` names no ground, and `water_live.h` says the store's plane comes after the four it has (`k_state_planes` = 4). Nothing draws a store.

**Left.**
- (a) The store's plane on the card, held to the reference's case: M. Needs nothing; one row on `water_step.slang` at a time. Its card half can be built beside R273, which edits the resolve's files and not the step's.
- (b) The store drawn as wet ground, in R273's one wetness: M. Needs (a) and R273 merged, since both edit the files the resolve includes.

### R274: a live surface's flow detail

**Holds.** Nothing for a live body. The baked channel's surface already has a flow map and standing waves (`domain/gfx/shaders/water.slang`: the flow map's cycle, `water_channel_standing`), fed by the solve's speed; R274's form would read the state's velocity in the same place. **Left**: M, the design R271 gives. Needs R273 merged first, since both edit the water modules the resolve includes. Beside W193 (a) and W191 (b).

### W305 and W306 (under way on 2026-12-08)

**Held at `bf577905c`.** An edge's kind is one a side: a nibble of `StepParams::edges` (`water_live.h`, "each edge's water_state::Edge, four bits an edge") and `water_state::Edge` per side in the reference; the ghosts are per cell already (water_state.md, "Not yet built": "A baked edge along part of a side"). W280 (the reference's half) is open. `mixed_reaches` returns a list (`mixed_area.h`) and `mixed_domain` takes the first and refuses a second (above). Both rows' texts match the tree.

## What else the reading found

- `water_live.md`'s paragraph "The host's list and the owner's decision A" says the owner has not answered ADR-0081's decision A; ADR-0081 was accepted on 2026-11-29 with that decision as recommended. The constant behind it, `k_freeze_lag_ticks`, is the decision as taken. The paragraph is the module page's to mend.
- ADR-0081 decision 6 sizes the host's list at 128 beside a card queue of 64; the tree's one list is 64 (`k_owed_capacity`), as this stage has no card queue. Whoever builds the queue sizes both.
- ADR-0081 decision 11 has a tile's pages grown in `prepare` when it first wakes, and no case flies a live scene for allocations (W191 (d)), so nothing holds the frame loop's rule across the growth tiles bring.

## The order for the next nights

After the rows under way on 2026-12-08 are merged (W199's first order first, since it moves the step's bytes under the rest):

1. **Side by side, needing nothing else**: W191 (d), the frame loop's live flight and decision 15's case (S); W191 (e), engine-host's session (M); W192 (c) and (d), the pool's time and the fallback (S each); R274 (M), once R273 has merged; W191 (g), the idle slots' cost (S), once the apply pass has merged.
2. **Then one row on `water_step.slang` at a time, in this order**: W193 (a), the card's carried planes and dissipation (M); W197 (a), the store's plane (M); W193 (b), the foam's source in the reference and on the card (M); W191 (b), the events on the apply pass (M).
3. **On W253's tiles**: W254 (a) and (b), a tile's body and the switch for looking (M, S), with W191 (c) and W195 (a) beside them (S each); W254 (a), (b) and W191 (c) all edit engine-view's `live_water_view.cpp`, each in hunks of its own. W254 (b) is the first time the owner can see a live tile in the forest, with what it lacks said.
4. **Second order** (the second half of W199's own text, L), in the reference and then the card; ADR-0080 decision 9 confirms it comes before any live picture is judged, so it gates W193 (c), W192 (e) and W254 (e).
5. **Then** W197 (b) once R273 has merged; W254 (c), W193 (c) and (d); W191 (f), a domain started again from W252's lift past four times the world rate (a `Live` area still has only its load state); W192 (e), the owner's pond and dam; and W254 (d) in a forest window; then the owner's walk.
6. **Later and apart**: W195 (b), nested tiles (L), and W195 (c), the budgets' line.

**Decisions that are the owner's and still open on the chain.** [ADR-0086](../adr/0086-the-film-push-on-a-falling-bed-capped-at-a-cell.md) is *Proposed*: the film's push capped at one cell's width, in every step the chain runs, with W299's measurement (roadmap W299, "the decision is the owner's") favouring no cap at a drop's foot; a change there moves the step's bytes under every row above. W313 waits on the owner's word to take out the code that reads version 15's `live_water` object, which the forest's scene still writes. The judgements by eye (decision 6(b)'s look, decision 5's seam, the forest walk) are the owner's by ADR-0083 and are not open decisions until there is something to look at.
