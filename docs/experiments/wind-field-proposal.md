# A wind that knows what stands in it: the design (W210)

Roadmap W210 (2026-11-28); the sources are [the grounding page](wind-among-obstacles.md), and every number below that is not the engine's own choice is cited there. **Nothing here is built** (the plan's rows are W214 to W219, below); the decision it asks for is [ADR-0082](../adr/0082-the-wind-at-a-place-is-a-response-by-direction.md), proposed. The owner's words: "wind tunnels through buildings, low pressure because of an adjacent wind tunnel, calm areas because they're sheltered".

## Who reads the wind, and what each needs

From the code at 2d9ed3189. Every reader today takes one wind for the whole scene — the scene's (`gfx::wind_at`, `gfx::wind_gust` at the sky's hour and the world's clock), the live one (`gfx::WindLive`, `FrameDesc::wind`) or a hand tunable — and only the gusts depend on the place.

| Reader | Where, today | What it takes now | What a place-aware wind must give it |
|---|---|---|---|
| **The trees' sway** | `renderer::scene_flora_wind` → `GpuScene::flora_frame` → `deform.slang`'s flora stage | one direction and one strength for the scene, the gust at the origin over the 5 m/s mean day; each instance's own gust phase from its seed (`flora_gust`) | per **instance**, at its crown's height (5 to 40 m): a factor on the mean, a turned direction, a turbulence factor on its gust; changes when the wind's direction or strength moves, not per frame |
| **The grass field** (the field kind, the sward) | `flora_field_frame`, the frame's field block (`FloraFieldFrame::wind`), two travelling gust waves | one direction and strength for every blade; the gust waves' phases at the eye | per **patch** of a few metres at 0.1 to 1 m: the factor and the direction, so a lee's sward stands still and a street's lies along the street; on the card, since the blades are |
| **A water body's waves** | `renderer::water_wind_frame` per body; `gfx::sea_state` over its fetch; the live wind stepped by `sea_step` | the scene's or the live wind, one per body | per **body**: the wind over its area (a pool behind a wall at the wall's lee; G-T72's "a sheltered basin stays flat while the harbour does not"); later per **place** on a body for the cat's paws and a lake's sheltered shore |
| **The ears** | `world_sound::WorldField`: each source's gust at its own place; the listener's ears at 1.7 m with S114's shelter (`ShelterSource`, a host's height table probed upwind) | the scene's or the live wind; the lee by S114's three-point choice | at the **listener** (1.7 m) and at each crown it voices: the factor and the turbulence, replacing the probes and the 0.3 choice; and the exposure map S42 asks for (the wind as the light) |
| **The media** | `systems/volumetrics`: the dust and crest plumes from the dunes' record (`terrain::WindRecord`), the fire's smoke from "the wind at the fire" (`medium.slang`'s fire block) | the dunes' record, or the scene's wind at a fire | at a **point** for each fire, a plume's start; later a **volume** for advected smoke and blown sand, with the vertical component (downwash brings smoke down a face) |
| **The sand's ripples** | `ground_detail`: direction and strength from the dunes' record; a lee by the ground's slope (`lee_tan_*`) | the record's wind | a ruin's lee the slope cannot see (the "shelter the normal cannot see" of [the sand's second pass](sand-detail-second-pass-2026-09-29.md)) |
| **A game** | ABI 13's `wind_state`, `wind_set`, `wind_gust` | the live state | the wind **here** for its player and its NPCs (P2's shelter query; a flag, a coat, a hat blown off) |
| **Later**: cloth, particles, rain and snow, drifts (W35) | — | — | a 3-vector at a point, the vertical included; for drifts the time-integrated exposure by sector, which is the field's speed factor under the wind rose |

So the needs are: **the mean as a 3-vector, the turbulence's strength, at a height**, mostly near the ground (0.1 to 2 m) and at crowns (to 40 m); in space, a few metres among buildings and tens of metres over open ground; in time, as fast as the scene's or the live wind changes, which is the one thing a field may not lag (a key's press is a Beaufort force at once); on the CPU for instances, bodies, sources and games, on the card for blades.

## The design

### What the field is

**The wind at a place is the scene's wind times the place's response to it, and the response is stored by direction.** For each cell of the field and each of **16 direction sectors** (22.5° each, the sectors of the terrain's wind rose, `terrain::k_rose_sectors`), the cell holds the response to a unit free wind blowing to that sector's centre:

| Bytes | What | Range |
|---|---|---|
| `i8` along, `i8` across | the local mean wind's components along and across the sector's free wind, over the free wind at the same height (the amplification factor of the pedestrian-wind literature, signed and turned) | ±2, steps of 1/64 |
| `i8` up | the vertical component, over the free wind (downwash at a tall face, the lift over a crest) | ±2 |
| `u8` turbulence | the local gusts' standard deviation over the free wind's at the same height | 0 to 4, steps of 1/64 |

Four bytes a cell and a sector, sixty-four a cell. The reverse flow of a cavity and a canyon's floor is an **along** below zero; a street's channelling is the along and across turned onto the street; a lee is a small along with a large turbulence. A wind between two sectors takes the two neighbours' responses, turned into the world's frame and blended linearly by the angle; the speed **scales** the response and never changes it, because the amplification factor of neutral flow round sharp-edged obstacles does not depend on the speed (the reason one tunnel run a direction serves every speed: [grounding](wind-among-obstacles.md#among-buildings)).

**Why stored by sector and scaled by speed, and not solved again when the wind changes.** The live wind changes by a Beaufort force on a key's press and veers continuously under a track or a climate; a solve of the fast models' kind costs seconds to minutes a square kilometre on the CPU and about a second on a GPU ([grounding](wind-among-obstacles.md#the-fast-models)), so a solve on change would lag the trees behind the key by seconds, would spend the card whenever the wind veers, and would make the picture at a time depend on when the last solve finished. A stored response costs two brick reads and a blend at each sample, follows any wind at once, and keeps every reader a function of the time as ADR-0066 requires. What it gives up: winds slow enough for the city's own heat and the night's stability to rule (under 3 to 5 m/s) are drawn as the neutral response scaled down, which is the wrong pattern at the right (small) speed; and a valley's thermal and pressure-driven winds, which can blow against the wind above, are not in it.

**Sixteen sectors is a choice the reference measures**, not a source's: the error of the blend against 64 sectors on the reference's street fixture (a canyon's channelling is the response that turns fastest with the angle) is the first number W214 reports, and 32 is the fallback.

### Its heights

The field is **2.5-dimensional**: each cell holds the response at the **pedestrian layer** (2 m above its ground) and one more byte, its **blending height** h_b (the height of what stands round it — the roofs of its street, a canopy's top — 1 m steps, to 255 m). A reader at height z takes the cell's response below h_b and blends it to the coarse layer's (below) between h_b and 2 h_b (a choice: the roughness sublayer is commonly taken 2 to 5 obstacle heights deep, and 2 keeps a tower's top from feeling its street). A crown at 15 m in a 10 m street lies in the blend; a crown in a park feels the park's cell. The vertical structure of a cavity (its reversed flow under H, recovered above) is what the blend gives at the coarse level of detail the readers need.

### Two levels, sparse

- **The coarse layer**: 32 m cells over every tile whose ground has relief or a forest, the **terrain's** response — Taylor and Lee's crest speed-up for slopes up to 0.3, the lee's shelter by Winstral's maximum upwind slope with the separated reach of 2 to 3 heights behind a lee steeper than 0.3, a forest's canopy as an exponential profile below its top and its edge's 10-height adjustment, a clearing's or a lake's 50-height shelter downwind of trees, windbreaks by density from the extension service's table.
- **The fine layer**: 4 m cells (8 m where only vegetation stands) in **bricks of 8 by 8 cells**, only where something stands near enough to change the wind by more than 2 %: within three cavity lengths downwind of an obstacle, a displacement length upwind and its width across, by the union of the sectors. A brick outside that is not stored: it is the coarse layer's.

The response of a place is the coarse layer's times the fine layer's (factors multiply, turns add), so a street on a hillside is a street's response to a hill's wind.

**Memory, computed from the layout.** A fine brick is 8 × 8 cells × 16 sectors × 4 bytes = **4 KiB** (plus its 64 blending heights). A dense city centre, fine everywhere: 62,500 cells and 977 bricks a square kilometre, **3.9 MiB/km²**; a suburb or a village at a third of its ground in reach, about 1.3 MiB/km². The coarse layer is 977 cells a km², **61 KiB/km²**. The Toronto proof of concept's few square kilometres of downtown would hold about 10 to 20 MiB on the CPU, all of it a tile's own and released with the tile; the forest's staging (trees, a lake, little relief of buildings) about the coarse layer and its edges, under 2 MiB. **On the card**: only what the blades read, the bricks of the tiles round the eye, about 2 MiB at a city's density for a 768 m square (W216 decides between that and per-patch values written by the CPU, by measurement). A scene with no field holds nothing, on either side.

### Where it is built

**A derived step of the content build, per tile, keyed by what it reads** — the obstacles in the tile and in its apron (everything upwind close enough to reach it: five heights of the tallest obstacle along the wind and three across, after Hertwig's 500 by 300 m behind a 100 m building, and the terrain's 300 m shelter search), the terrain's heights there, the vegetation's heights and kinds, the options and a version constant — written content-addressed under `ddc/` as its own small file (not a `.clusters` section), and **built on a worker at the load or at a tile's arrival when the cache misses**, as a mesh is. Its inputs are what the scene already says: **buildings as the boxes their collision declares** (`Instance.collision`'s box since W206, the shape an authored city's buildings already carry; the mesh's proxy where none is declared), the terrain's set, and the flora's instances (crown height and width, and a porosity by kind: a conifer 40 to 60 %, a deciduous tree 25 to 35 %, a hedge row 60 to 80 %, from the windbreak table).

**The model inside the build** is the empirical diagnostic family made mass-consistent: Röckle's zones round each box (displacement, upwind vortex, rooftop, cavity of Fackrell's length, wake of three cavities, street canyon by Oke's regime), Cionco's canopy profile, the terrain's closed forms, then the variational adjustment to zero divergence on a coarse 3-D grid of the tile (4 m by 4 m by 2 to 4 m to twice the tallest roof), whose λ field is also what carries a channelled street's flow round a junction into its side streets. It is solved once per sector. The fine layer's 2 m slice and the blending heights are what is kept; the 3-D grid is not.

**What the build costs is the reference's to measure** (W214's bench), against a budget of **under a second of one worker for a 256 m city tile** at 4 m and 16 sectors: 64 × 64 × 16 cells × 16 sectors is 1.05 million cell-sectors, and a few hundred relaxation sweeps of a 7-point stencil at a few nanoseconds a cell is a fraction of a second, which QUIC-URB's minutes for several square kilometres at finer cells is consistent with. A streamed city's tiles arrive faster than that only when flown over, and a tile whose field is not built yet reads the coarse layer meanwhile (the trees and water in it sway with the open wind for a second). If the measured cost is over budget, the build moves to the card at a tile's arrival (W219), held to the CPU reference.

**A document edit** to a building or the ground marks its tile's field and the tiles in its reach stale; the old field is read until the worker's new one is swapped in.

### How each reader samples it

One sampler, in `domain/gfx` beside `wind.h` (a header the renderer, the sound and a game can read without linking a capability, the way `wind.h` is): `wind_here(view, free_wind, place, height) → {mean 3-vector, turbulence factor}`, where `free_wind` is what the reader takes today (the scene's, the hand tunable's or the live wind with its forced gust, `wind_live_speed`) and `place` a `WorldPos` reduced against the field tile's corner in whole millimetres (ADR-0053: no absolute position in a float; the card's sampler, if W216 puts one there, takes the cell from the instance's cell and its local part as `terrain_uv_offset` does). The gust at a place is then **mean + turbulence × (the free gust − the free mean)**: the scene's Kaimal sines, frozen and carried as now, scaled by the place's turbulence, so a cavity's tree stirs both ways about a mean near zero.

- **Trees**: the CPU samples each swaying instance at its crown's middle when the free wind's sector blend or speed moved by a part in a hundred (and on a tile's arrival), and writes a per-instance wind word (strength factor, turn, turbulence; 8 bytes) the flora stage reads in place of the frame's; the padding ladder takes the largest factor of a rung's instances, so a channelled street's trees are padded for their street.
- **Grass**: per patch of the field kind, written beside the frame's field block, or the near bricks on the card: W216 measures both.
- **Water**: per body, the response averaged over its area and squared before the root (a wave's forcing goes as the wind's square), so a pool in a courtyard takes its courtyard's wind and a harbour its own; under the onset (1.5 m/s at 10 m, [fetch-limited-waves](fetch-limited-waves.md#the-numbers-chosen)) a body stays glass.
- **The ears**: the listener's cell at 1.7 m in place of `ShelterSource`'s probes, and each crown's at its place; the exposure map is the field's pedestrian speed factor, which with the terrain's wind rose (`rose_between`) is also the sand's drift and the player's shelter (P2): one map serving sound, deposition and shelter, as plan 13 asks.
- **The media**: a fire's smoke at the fire's place and its plume's height; the dust and crest plumes at their start; later an advected volume reads the 3-vector.

### What a scene with nothing declared costs

**Nothing.** A scene opts in (a field block under `Sky.wind`, W215; the `Scene` root gains nothing); with none, no tile builds a field, no file is read, the sampler's view is empty and every reader takes the free wind exactly as it does now — one test a reader a frame, the trees' per-instance word unallocated and the flora stage's pipeline the one it compiles today (the word is read behind a flag of the frame's flora block, not a new specialization constant; six of the eight are in use). Each stage that wires a reader shows it by a pair on a field-less scene and by the pipeline that scene compiles.

### Its level of detail

The fine layer near the eye and the coarse layer everywhere: a tile beyond the streamed set, a far ring's trees and a still form (whose lean is baked at the scene's wind, flora.md) read the coarse layer or nothing. Nothing about the field depends on the eye: a tile's field is the same bytes whenever it is built.

### Its determinism

The build is a function of its inputs alone: content-addressed, merged by brick index and never by completion order, the same bytes from every toolchain (floating-point contraction is off tree-wide, ADR-0035; the reference's golden hash is taken on MSVC and reproduced by GCC and Clang, as the cluster build's is). The sample is a pure function of the field, the free wind and the place, so a capture at a time is the same picture however the time was reached. The trees', the water's and the ears' use is presentation and enters no hash; a game's shelter query reads the same bytes, so it is the same on every machine that built the same scene.

## "Low pressure beside a tunnel": what it moves, and when the model has it

The physics ([grounding](wind-among-obstacles.md#among-buildings), "Pressure on the faces"): a building's lee and sides are at a suction of 0.1 to 0.9 velocity pressures and its windward face at a pressure of 0.5 to 0.9, so every gap that joins the two — a passage through a slab block, an arcade, an open ground floor, a door left open — draws air through at about 0.84 to 1.26 of the wind at the roof's height, which at the ground is up to twice the open wind beside it; and a channelled street's mouth draws air out of or into the side streets that meet it. In the picture and the sound that is:

- **An arcade or a passage through a building blows hard** while the street beside it is calm: its trees, its grass, a puddle's ripples, smoke and leaves drawn **through** it from the windward side to the lee. The fine layer has it only if the passage is in the obstacle set as a gap: a building declared as one box has no passage. So **stage W219**: an opening a scene declares (a passage's box cut from its building, or a door), with its flow from the faces' pressure difference.
- **A junction's side streets** take the channelled street's flow turned into them, or feed it: the field's direction at the junction. **Stage W214/W215**: the mass-consistent step distributes it, with the measured caveat that the diagnostic models get junctions roughly at best.
- **Doors, windows and curtains**: the pressure difference across an opening is the force on a door and on a curtain, and the speed through a gap is the pitch and level of its whistle (S42's Aeolian emitters at gaps and edges). It needs the faces' pressure coefficients by sector, a byte a face a sector on the obstacle list (from the digest's ranges by the face's angle to the wind at first): **stage W219**, for cloth and sound to read.

## The stages

Each a night or less; what the owner would see first is the guess the brief gave, and the design confirms it: **sheltered and channelled trees and water along a street and in a lee**, at W216, because those are the readers whose stillness or alignment a walker reads at a glance, and the field's cavities and canyons are what the fast models get right.

| Row | Stage | What the owner sees |
|---|---|---|
| **W214** | **The reference**: the field's model on the CPU as a capability (`wind_field`, domain layer, `ENGINE_WITH_WIND_FIELD`, no consumer), boxes, terrain and canopies in, sixteen sectors out; held by cases against the grounding's numbers (a cube's cavity within 1.43 to 1.72 H, Oke's regime by H/W, a passage's flow within the free field's +8 %, a windbreak's lee on the extension service's rows, a ridge's crest at Taylor and Lee's, the divergence the step leaves under its tolerance) and the error of sixteen sectors against 64; a bench for a city block and a square kilometre of terrain | nothing (numbers) |
| **W215** | **The field as derived data**: the scene's opt-in, the per-tile build from collision boxes, terrain and flora on a worker at load and at a tile's arrival, cached under `ddc/`, the sampler and its view; `engine-content` prints a field's summary; memory and load time measured on a city fixture, the Toronto proof of concept's scene and the forest's staging | nothing yet, or a debug view of the speed factor as a map |
| **W216** | **The first readers**: the trees by instance, the grass by patch, the water by body, a fire's smoke | trees still in a courtyard and leaning along a street; a pool behind a wall glassy while the harbour chops; smoke running down a street |
| **W217** | **The ears and the exposure map**: the listener's and each crown's wind from the field (S114's probes retired), the map as the sand's drift (W35) and the player's shelter (P2), Lawson's classes as a check view | the wind's roar dropping in a lee and rising at a tower's foot; a game's "find shelter" |
| **W218** | **The media and the vertical**: the dust and the crest plumes, rain and snow slanting with the local wind, smoke brought down a face by the downwash; particles and cloth when they exist | snow swirling in a lee, rain driven sideways at a corner |
| **W219** | **Openings and pressure**: a declared passage or door carries the pressure-driven flow; faces' pressure by sector for doors, curtains and the whistle at a gap; the build on the card at a tile's arrival if W215 measured the CPU over budget | the arcade's gale; a door that bangs, a curtain pulled out |

## Open questions for the owner

- A field is opt-in by the scene's wind block. An alternative is on whenever a scene has a wind and buildings, at the memory above; the design keeps it opt-in so that nothing changes for a scene that did not ask.
- The diagnostic models' known faults — corners too weak, wide buildings' edges too strong, an isolated tree's wake missing — are the field's too. A tunnel-grade field is a CFD solve per sector at hours a block, which a content build could cache but not a session's edit; the design does not take it.
