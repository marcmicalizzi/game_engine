# city (domain, capability)

**Purpose.** Island City's generator ([13 §13.2](../plan/13-reference-consumer-games.md#132-consumer-b--island-city)): the **plan** of a whole island — coastline, districts, the street graph by class, blocks, lots, parks, plazas and civic reservations — and the **building grammar** that turns one lot of it into a building description, from footprint to furniture zones, with an **occupancy summary** for the NPC work to come. It also holds the **validators** whose pass rate is [E18](../experiments/e18-island-city-yield.md)'s yield, the **per-tile query** a world ring would materialize from, and the **proxy scene fragment** that lets a city be looked at before any kit exists. It builds no meshes, touches no GPU, places no furniture and simulates no one: the kits, the furnishing and the residents arrive later, on the description this module writes. An optional capability ([ADR-0027](../adr/0027-additive-capabilities.md)): `ENGINE_WITH_CITY=OFF`, or a `*-minimal` preset, leaves it out, and `engine-content city` then refuses with a sentence.

**Why this shape.** [ADR-0044](../adr/0044-island-city-plan-and-building-grammar.md) records the decisions and the alternatives; in short:

- **Two levels: a whole-island plan, then buildings per lot.** Island City is finite, and its streets are a property of the island, not of a tile: an arterial crosses dozens of tiles, a district is a region, and "a park within walking distance of every dwelling" is a question about the whole city. A street network assembled tile by tile could be connected, and free of dead-end arterials, only by luck, and every park rule would need a neighbourhood it cannot see. So the plan is made once, from the parameters, and cached as a derived node (`ddc/city/<key>/plan.json`); every building is then a pure function of (plan, lot), which a tile materializes on demand: a tile's content is the lots that touch it (`lots_in_tile`), and materializing a tile twice yields the same buildings. The plan is small (the default 4 km island is 9,165 lots in a 3.2 MB file) and cheap (21 ms in a debug build), so paying for it once is no burden; the buildings are the volume, and they are the part that is per tile.
- **Integers decide, floats only describe.** Every seeded choice is integer arithmetic on centimetres and Q16 fractions, every draw the engine's `hash_combine` of (seed, purpose, index), the coastline's and the mountain axis's angles a 64-step Q14 table rather than `cos`, and the authored metres are converted once, when read, with `llround` of the f32 widened to f64. Floats appear only in the proxy fragment's metres. So a plan at a seed and a building at a lot are the same bytes from MSVC, GCC and Clang, at x86-64-v2 and v3 — the content build's rule ([ADR-0035](../adr/0035-no-floating-point-contraction.md)) and the ruins' ([ruins](ruins.md)) applied to a city — pinned by golden hashes, and the output never depends on the thread count (merged by block and lot, never by completion order).
- **A description, not meshes.** A building is floors, cores, spaces, units, walls as centre lines with a thickness and openings, doors, windows and furniture zones. Meshes are the kits' business ([07 §7.6](../plan/07-content-pipeline.md#76-procedural-generation-volume-content)), the kits do not exist yet, and a description is what every later consumer reads — the kit assembler, the furnisher, the navigation mesh, the NPC routines, the interior-cell streaming of [13 §13.4](../plan/13-reference-consumer-games.md#134-requirements-the-consumers-add-or-sharpen) item 10. The walls sit on a 2 m module (a parameter), the ruins' default, so a kit in the ruins' socket convention can attach to them later; nothing here designs that attachment.
- **Proxies first.** Until a kit exists the city is drawn as a dozen unit boxes instanced per element and scaled to it — a district is tens of thousands of instances of twelve meshes, which is what the renderer's instance-of-mesh model is for — written as a scene fragment by `engine-content city fragment`. The scene reader does **not** link this generator: its registration point for generators is being designed on the owner's side ([ADR-0037](../adr/0037-scene-reader-links-ruins-where-configured.md)'s revisit), and until it exists the fragment is how a city is viewed.
- **The validators are the review loop.** Every building runs through the validators, which read the description and nothing of how it was made; a failure is categorized by the rule it broke and never repaired, so a report says which rule of the grammar to fix (13 §13.2, "Agent role").

**Owned data.** `Params` (an island's parameters, converted), a `Plan` (its districts, streets, graph, blocks, lots, parks and per-tile index), and the `Building`s the grammar fills — each a value the caller holds; nothing is global. The authored types, the plan file and the building file are the capability's own schema, `domain/city/schemas/city.schema` (`engine.city`).

## Parameters and style tables

`engine.city.IslandParams`, JSON; `engine-content city params <file>` writes the defaults with every table spelled out. A file may leave any table empty (and most fields out): what it omits is the default, and the plan's key is taken over the filled-in form, so two files that differ only in spelling defaults out are one island. Everything is metres, degrees and fractions as authored, converted once to centimetres, 64ths of a turn and Q16.

| field | default | what |
|---|---|---|
| `seed` | 1 | the island's seed: with the parameters, the only input the plan is drawn from |
| `radius`, `coast_roughness` | 2,000 m, 0.1 | the seeded outline: 64 vertices whose radii are the mean plus five seeded harmonics |
| `coastline` | empty | an authored polygon (metres, counter-clockwise from above) that replaces the outline |
| `mountain_deg`, `mountain_share` | 90°, 0.3 | the mountain's direction and the share of the island's extent along it the mountain and its wilderness take |
| `greenbelt` | 150 m | the band between the city and the mountain |
| `harbour_deg`, `harbour_width`, `harbour_depth` | 270°, 800 m, 350 m | a cosine bay carved into the coast |
| `tile_size` | 64 m | the world's tile ([03 §3.7](../plan/03-data-model.md#37-spatial-partition)): the per-tile query's unit |
| `arterial_spacing`, `arterial_jitter` | 480 m, 0.12 | the arterial grid, anchored at the island's centre, each line jittered by a draw |
| `district_size` | 800 m | a district's typical extent: how many district seeds the city gets |
| `district_mix` | below | each kind's share of the city |
| `styles` | below | one per district kind |
| `street_widths` | arterial 32 m, collector 22, local 14, alley 6, pedestrian 8 | a class's width, centre line to centre line of its kerbs' setback |
| `parks` | walking distance 400 m, central share 2.5% | the park rules |
| `civic` | 1 hospital, 1 university, 2 stations, 1 government | the civic reservations |
| `building` | below | the grammar's building-wide rules and the validators' limits |
| `hours` | retail 9–19 Mon–Sat, office 8–18 Mon–Fri, industrial 6–22 Mon–Fri, medical all day, education 8–17 Mon–Fri, civic 8:30–16:30 Mon–Fri, transport 5–1 every day | opening hours by workplace kind |
| `overrides` | empty | authored pins ([below](#authored-overrides)) |

**The district styles** (`engine.city.DistrictStyle`, the defaults `default_style(kind)` gives; the mix is downtown 8%, industrial 12%, old town 7%, waterfront 9%, campus 6%, mixed use 24%, residential 34%):

| kind | street pattern | block side | lot layout | lot width × depth | setbacks front/side/rear | coverage | floors | height | park share | archetypes |
|---|---|---|---|---|---|---|---|---|---|---|
| downtown | grid, midblock alleys | 80–140 m | rows backing on an alley | 26–44 × 24–64 m | 0 / 0 / 3 m | 0.7 | 10–40 | 140 m | 4% | towers 5, offices 4, mid-rise 1 |
| mixed use | coarse grid | 90–170 m | perimeter with a courtyard | 14–26 × 16–22 m | 0 / 0 / 2 m | 0.8 | 4–8 | 30 m | 6% | mid-rise 6, offices 1 |
| residential | closes (cul-de-sacs) | 60–240 m | rows round a close | 7–18 × 26–32 m | 4 / 1.5 / 6 m | 0.5 | 2–3 | 12 m | 8% | terraced 5, detached 4 |
| old town | organic: jittered lines, merges, lanes, squares | 36–130 m | perimeter | 9–16 × 13–18 m | 0 / 0 / 2 m | 0.85 | 3–5 | 20 m | 5% | mid-rise 6, terraced 2 |
| industrial and port | wide | 120–260 m | across the whole block | 40–80 m wide | 6 / 4 / 6 m | 0.6 | 1–3 | 16 m | 3% | warehouses 8, offices 1 |
| waterfront | coarse grid, a park strip on the coast | 70–160 m | perimeter | 14–26 × 16–22 m | 2 / 0 / 2 m | 0.75 | 4–10 | 40 m | 12% | mid-rise 6, offices 1 |
| campus | wide | 120–260 m | across the whole block, every lot civic | 50–120 m wide | 10 / 8 / 10 m | 0.45 | 3–6 | 30 m | 12% | civic shell |

The old town's `square_chance`, `lane_chance` and `merge_chance` are 0.12, 0.3 and 0.15; the dwelling mix (`unit_mix`, studio to three bedrooms) is 25/40/25/10% downtown, 20/35/30/15% in mixed use, 30/40/20/10% in the old town and 15/35/35/15% on the waterfront.

**The building rules** (`engine.city.BuildingRules`): a 2 m module; floors 3.2 m and a 4.2 m ground floor; walls 0.30 m exterior, 0.25 m core, 0.20 m party, 0.10 m partition; corridors 1.8 m (2.8 m in a civic shell); a 2.4 m service band; dwelling depths 6.4–8.8 m; two stairs from 4 floors, at least a third of the footprint's diagonal apart; 30 m from a unit's entry to a stair; stairs 2.8 m, elevator cars 2.4 m, shafts 1.4 m; an elevator from 5 floors and one per 60 units or 250 workplaces above the ground; spans of 9 m (frames), 7 m (houses) and 30 m (a hall's portal frames); doors 0.9 m, entrances 1.4 m, loading doors 4 m; windows 1.4 m from a 0.9 m sill to a 2.3 m head; a 1.6 × 2.0 m bed with 0.6 m of clearance; 10, 25, 80 and 20 m² a workplace in offices, shops, industry and civic buildings; and each room semantic's minimum (a living room 3.2 × 4.0 m, a bedroom 2.6 × 2.8, a bathroom 1.6 × 2.0, a WC 0.9 × 1.4, a shop floor 3.0 × 4.0, an open office 3.6 × 4.0, …).

**Which numbers are choices, not findings.** The plan (13 §13.8) leaves the island's size, the first archetypes and their proportions open. Every number above is a default chosen to be defensible — typical European block and lot dimensions, common building-code rules of thumb for egress, daylight and bedroom size — and a parameter; ADR-0044's open questions list them. None has been checked against a picture: the owner's fly-through over the proxy fragment is the first look.

## The plan

`generate_plan(params, plan, error, jobs)`, in order, each stage from its own draws and reading only what the stages before it fixed:

1. **The coastline and the mountain.** The seeded outline (or the authored polygon), the harbour carved into it; the mountain axis a Q14 direction, the city ending `greenbelt` short of where the mountain begins.
2. **The arterial grid** over the island's bounds, anchored at its centre so the same parameters give the same lines whatever the coast does, each jittered by its own draw and snapped to the module. The cells between arterials are **superblocks**, each classed city (any of nine sample points on land and short of the city limit), greenbelt, or nothing.
3. **Districts**: seed superblocks taken in the order the seed ranks them, each at least 0.6 of a district's extent from those taken, as many as the city's area over `district_size²`; every superblock goes to the nearest seed. Kinds follow the island's shape and the mix: in the order downtown, industrial, old town, waterfront, campus, mixed use, each kind takes the unassigned districts it scores best on while that brings its area nearer its share — downtown nearest the **anchor** (the city's centroid pulled 30% toward the harbour), industry and port nearest the harbour and only on the coast, the old town between the harbour and the anchor, the waterfront the most coastal, campus and mixed use nearest the anchor — and whatever is left is residential. Downtown takes at least one. Then the district pins.
4. **The central park**: the superblocks nearest the anchor that are not downtown, industrial or coastal, as many as its share asks for, each one park block with no internal streets.
5. **Streets and blocks, superblock by superblock**, by the district's pattern: a number of cells per axis that keeps each block inside the style's range (drawn per superblock), the middle line of three or more a **collector**, the rest **locals**; `Wide` patterns are all collectors; `Organic` jitters its lines by up to a fifth of a cell (never past the style's range), merges a cell with its neighbour by `merge_chance` where the merged block stays in range, makes a lane of a line **pedestrian** by `lane_chance`, and turns the block at a junction into a **square** by `square_chance`. A block is kept when its corners and centre are on land: in the city when every corner is short of the city limit, as **greenbelt** when one is past it and one short of the mountain.
6. **The graph**: nodes at every block corner and interior-street end, a segment for each stretch of a street between consecutive nodes on its line. Blocks off the graph's main component (cut off by the coast or the mountain) are dropped rather than left unreachable. Then the street pins, and **the lane rule**: a pedestrian lane that would end an arterial is a local street. Each block's buildable rectangle is its centre-line rectangle less half of each side's street.
7. **Parks by block** (after the park pins): the waterfront's blocks with water a block's extent beyond a side; then each district's **district parks**, the blocks nearest its centre, until its park share is met. **Civic blocks**: hospitals in mixed use (residential failing that), stations downtown (mixed use), government in the old town (downtown), each the block nearest the anchor and the next at least a kilometre from those taken; a campus district's lots are all university, and a city with no campus reserves universities in mixed use. A civic block outside a campus is one lot, never subdivided.
8. **Lots, block by block**, on the pool when there is one and joined in block order: by the style's layout — **perimeter** (a strip of lots along each side at a drawn depth, a courtyard left in the middle), **rows** (two rows back to back), **whole** (lots across the block fronting its wider long side), **alley rows** (two rows backing onto a service alley down the long axis, the alley an interior street joined to the two short sides), **close rows** (a close down the long axis from one short side, lots either side of it fronting it and a row across its head) — each run cut at a width drawn in the style's range, on a 10 cm grid. A lot's **archetype** is drawn by the style's weights among those that fit its width along the street and its depth; a lot nothing fits takes the first that does of mid-rise, detached, terraced and warehouse, and one too small for any is a pocket park.
9. **The walking distance**: every dwelling lot, in lot order, within `walk_distance` of a park (to the park's edge); where one is not, the lot of its block nearest the block's centre becomes a **pocket park**. Then the civic pins on lots, the final graph with the closes and alleys, and the per-tile index.

**Ids are stable, and composed from the arterial grid**, which no pin changes: a superblock is its cell's index; a block `superblock × 256 + its cell`; a lot `block × 1024 + its place in the block`; a street an arterial line (`0..`) or `2^20 + superblock × 1024 +` a line (`m`, or `256 + k`) or an interior street (`512 + the block's cell`). So a pin names the same thing whatever else is pinned; a district pin changes the pattern of the superblocks the district covers and renumbers what lies inside them, and nothing else.

**What the default island is** (`engine-content city plan` of the defaults, seed 1): 19 districts over 9.0 km² — 6 residential (3.45 km²), 4 mixed use (2.15), 2 old town (0.93), 2 downtown (0.80), 1 campus (0.73), 3 industrial (0.68), 1 waterfront (0.30); 434 streets (41 km of arterials, 38 of collectors, 92 of locals, 7.6 of alleys, 2.6 of pedestrian lanes) as 1,786 segments between 1,096 nodes; 631 blocks and 9,165 lots (3,541 mid-rise over shops, 2,595 detached houses, 2,457 terraced, 353 offices, 118 towers, 53 civic shells, 48 warehouses); 178 parks over 1.33 km² (a central park, 26 district parks, 67 pocket parks, 15 squares, 3 waterfront blocks, 66 greenbelt blocks); a hospital, two stations, a government building and 49 university lots.

## The plan as a derived node

The plan's **key** is `plan_key(params)`: the engine's hash of the parameters' canonical JSON (defaults filled in) combined with `k_generator_version`, which is bumped whenever a change makes the same parameters give a different plan or building. **A key does not move because a type gained a field nobody set**: a member of the building rules that is null is left out of what is hashed, at any depth inside them, so a limit nobody set in a set of limits that was given is left out too. A member that is set always counts, a zero and an empty set of limits included. **The rule covers `building` alone**; everything else is hashed as it is written, so an optional field added elsewhere in the parameters would move every key. `engine-content city plan <params> --cache` writes `<ddc>/city/<key>/plan.json` (the root `<repo>/ddc` or `--ddc`) and, the second time, finds it there and makes nothing. The file (`engine.city.PlanFile`) carries the parameters, the coastline, the arterial lines, the mountain axis and every district, street, block, lot and park in integer centimetres, with the key and `hash_plan`; reading it back rebuilds the graph and the tile index with the functions that built them and refuses a file whose records do not hash to what it carries or whose generator version is not this build's. Derived data is never committed.

## Authored overrides

An authored layer is sparse: `overrides` pins a few ids and everything else is generated around them.

| pin | what it does |
|---|---|
| `District`, `district_kind` | the district's kind, after the rules gave it one; its superblocks take the new kind's pattern and lots |
| `Street`, `street_class` | the street's class (and width) along its whole length, after the graph is built; the lane rule never touches a pinned street |
| `Park`, `park` | the block becomes a park of that kind; `None` keeps the waterfront and district-park rules off it (a central or greenbelt superblock is not affected) |
| `Civic`, `civic` | the lot becomes a civic shell of that kind; `None` keeps the civic rules off its block |

A pin that names an id the plan does not have refuses the plan with a sentence ("no street 12345"), because an authored layer that silently stopped applying would be worse than one that fails.

## The per-tile query

`lots_in_tile(plan, tile)` is the lots whose **closed** rectangle touches the tile — closed, because a building's facade stands on its lot's line, and a proxy on a tile's edge belongs to the tile beyond it — from a sorted index of (tile, lot) built with the plan. `owner_tile(lot)` is the one tile holding the lot's centre, for a consumer that must see each building exactly once (a census of residents, a save). `tile_proxies(plan, tile, detail)` is everything a tile holds: the buildings of its lots generated at `detail`, their proxies and the ground's, keeping those anchored in the tile. Every proxy has one anchor (the centre of its bottom face) and the ground is cut along the tile grid first, so **a tile's content is the whole plan's content restricted to the tile**, piece for piece, and the tiles together are the whole; `plan_tests.cpp` asserts both over every tile of the small island.

**The world ring streams it** ([Where it attaches](#where-it-attaches)): the per-tile query is the placement generator `city`'s `tile`, which the world's generic placements consumer calls one tile at a time with the detail the LOD policy below gives the tile's ring — the consumer lives in `systems/world` and names no generator, so the city needed no edit to another capability to be streamed.

## Where it attaches

**The placement generator `city`** ([scene_gen](scene_gen.md), [ADR-0046](../adr/0046-scene-generators-register-themselves.md); `scene_generator.h`, `src/scene_generator.cpp`), registered from this module's own source by a `scene_gen::Registrar` — the module is `WHOLE_ARCHIVE` for it — so a scene names the city and neither the renderer nor the world links this capability:

```json
{"placements": [{"generator": "city", "params": {"plan": "ddc/city/<key>", "district": 1}}]}
```

The parameters are an `engine.city.CityEntry` (`city.schema`, read with the schema's reader, so an unknown field is refused with its path): `plan` (a directory holding `plan.json` — `engine-content city plan`'s output, the cache's `ddc/city/<key>/` — or the file, relative to the scene), one `tile` (`[x, z]`) or one `district` or neither, a `detail` (`Massing`, `Floors`, `Rooms`), and `meshes` (where the twelve proxy boxes are; empty is `proxy/` beside the plan file, and `open` writes them there when one is missing — they are a function of nothing, so a file already there is the right one). **`expand` is the fragment writer's content in memory**: a tile's proxies (`tile_proxies`, `rooms` by default), a district's buildings and ground (`floors`), or with neither every building lot and every street and park (`massing`, since a whole island in rooms is hundreds of thousands of instances) — one placement per proxy at the place its integer centimetres name, in f64 (`proxy_position`: one correctly rounded division, so a proxy 10,000 km out stands where the plan put it to a nanometre, [ADR-0053](../adr/0053-world-positions-are-f64-and-the-gpu-sees-none.md); the plan is world-anchored centimetres, so the city places in the world's own frame and has no site origin to place from), scaled as `make_fragment` scales its instance (`proxy_scale`, shared by both), each an instance of one of the twelve meshes (`city/massing`, …); the pool the reader offers generates the buildings past 32 lots, in runs of 256, appended in lot order. **`tile` is the per-tile query**: `tile_proxies` for the tile at `stage_for_distance` of the tile's ring's inner radius (rooms in the innermost ring, floors within 6 tiles, massing beyond), each building counted by the one tile that owns its lot (`owner_tile`); `occupies` is the plan's bounds and `representation` the ring's stage, so a tile moving between two rings of one stage is not built again. A streamed city's plan must be on the world's tile grid (`params.tile_cm`), or the entry is refused ("must be one grid"). Every placement's tag is 0 and every tile's kind 1: the city draws one kind of thing. `tests/scene_generator_tests.cpp` holds a district's expansion to the fragment `city fragment --district` writes, instance for instance, every streamed tile to `tile_proxies` at the ring's detail with each building counted once, and the refusals. A host links the capability for its registrar (engine-view and engine-host, where the configuration has it).

## The building grammar

`Grammar::generate(lot, stage, building)`, in the order 13 §13.2 writes it: footprint → structural grid → building type → floor count → vertical cores → entrances → service shafts → floor plans → units → room graphs → doors and windows → furniture zones. The building's frame puts its origin on the lot corner at the street's left, x along the front, z away from the street (`to_plan` maps a point to the plan, a rotation and never a reflection). Two layouts cover the seven archetypes the shipped tables deal, and a third the [point tower](#the-point-tower), which none does.

**Bars** — the apartment tower, mid-rise apartments over shops, the office, the civic shell:

1. **Footprint and grid.** The lot less its setbacks (a tower and a civic shell stand at least 6 m from their side lines, so they are free-standing); a structural bay of three modules (6 m), or half the width where that is narrower, never below two modules. The depth is the deepest bar that still leaves two bays under the district's coverage: **double-loaded** (a unit on each side of a corridor) where two dwelling depths and a corridor fit, else **single-loaded**; each side as deep as the rules allow up to `unit_depth_max`. The width is whole bays under the coverage, a tower no wider than twice its depth. A facade on a side line with no setback has no daylight (it abuts the neighbour).
2. **Floors**: the district style's range clamped to the archetype's (a tower 8–60, a mid-rise 3–8, an office 2–40, a civic shell 2–8 and a station 2), drawn, held under the district's height.
3. **Cores**: one stair, or two from `two_stair_floors`, and more wherever the travel distance asks for them, spread evenly along the bar and **alternately on the street side and the back side** when there is one; the street-side core nearest the middle is the main one, holding the elevators (their count from the smallest unit, so the estimate never falls short of what is built) and the **service shaft** (beside the cars where the bays leave room, else a strip along the core's facade side, so the stair still opens onto the corridor). **A bar too narrow for the cores its height asks for keeps the tallest floor count whose cores still fit**, since fewer floors need fewer cars and, under the thresholds, one stair.
4. **Entrances**: the ground floor's lobby, the bay beside the main core, opens onto the street and the corridor; a mid-rise's shops open onto the street.
5. **Units**, floor by floor, each side's runs between its cores (and the lobby) cut left to right: dwellings by the district's mix — a studio, one, two or three bedrooms, each program's width the module multiple its rooms' minimums need (4, 6, 10 and 12 m by default), a run's remainder added to its last unit, a run too short for a studio a storage room; shops, office suites and civic departments at drawn widths of 3–5 or 4–8 modules. The ground floor's street side of a mid-rise is shops.
6. **Room graphs**, unit by unit: a dwelling is a service band against the corridor — a bathroom, the **entry**, and a WC from two bedrooms — and against the facade the **living room and kitchen** and the bedrooms side by side; an office suite a reception and a WC, an open office and a meeting room; a shop its shop floor on the street, a back room and a WC; a civic department one zone with no room graph (the civic shell is massing, cores and corridors).

**Houses** — terraced (built to both side lines, whose side walls are party walls) and detached (inside its side setbacks, exposed on four sides): a strip along one party wall holds the hall, the stair and the landings; the rest of the width is columns of rooms no wider than a house's span, front and back. The ground floor's front column is the kitchen and the rest living rooms, a WC behind the stair; an upper floor is bedrooms front and back, the first back one behind a bathroom. Two or three floors; a house is one unit spanning them.

**The warehouse**: a hall of 12 m bays behind a 6 m office strip (reception, WC, office), one floor twice the ground floor's height, loading doors on the back facade.

**Walls from the tiling.** A floor's spaces tile its footprint exactly (a test asserts it for every floor of 40 buildings), so every edge of every space is shared with another or on the facade. Each line is swept once; its stretches are labelled with the space on either side, and consecutive stretches with the same two spaces are one wall — a centre line between exactly two spaces (or one and the outside), which is what an opening needs to say what it connects. Its thickness follows from those two: exterior, core, party (between units, or a unit and circulation) or partition.

**Doors by the room-graph rule.** The entrances are the archetype's; circulation (stairs, elevators, the lobby, storage, every unit's entry but a shop's) opens onto the corridor; and inside a unit every room opens onto the most public room already reached that it shares a long enough wall with — an entry, a landing or a stair before a living room, a living room before a bedroom — so the doors are a tree rooted at the unit's entry. A room that shares no wall of a door's width with a reached one gets no door, and the reachability validator says so: the rule is the grammar's, the check is not. A shop's entrance goes at one end of its front, so a narrow shop keeps a window beside it (E18's first run found fourteen 6 m shops whose centred door left no pier for one). **Windows**: every habitable room, on each of its exterior walls on a facade with daylight, as many as the wall takes at a window's width with a pier either side, clear of the doors. **Furniture zones**, by semantic: a bed with its clearance, a kitchen run, a sofa and a table, a bath and a toilet, desks in rows, a counter and shelving, racking in a hall — zones, never furniture.

**Identity.** A building's seed is the island's seed and its lot's id through the engine's hash; its units and spaces are numbered in the order the grammar makes them. So (generator version, plan key, lot, unit) names the same apartment whenever it is generated again — the persistent identity 13 §13.2 asks for — and a persistent modification is keyed by it.

### The point tower

A tall dwelling block near square in plan: the stairs, the cars and the shaft in a core in the middle, a corridor round it, dwellings on all four sides, the floors above the ground alike (roadmap P28). **No shipped district gives it a weight**, so no default island holds one. A style that lists it, `{"archetype": "PointTower", "weight": 5}`, also needs [limits](#the-point-towers-limits) that size its stair, and is refused by name without them.

- **The plate** (`src/point_tower.h`): the deepest dwellings, the same on all four sides, whose plate the lot, the setbacks, the district's own coverage and the limits take. No draw is in it.
- **The core**: two rows, a stair at the opposite end of each, each row a stair's two flights deep (4.8 m at a 3.2 m floor with New York's stair, **a figure WAITING to be compared with its publisher's page**). The core is as long as the stairs' separation asks. One row holds cars and the shaft, the other more cars, each as many as fit and the limits allow a hoistway, and never over 255, which is what a core's record can count; a remainder is a store. There are never fewer than two cars, and the floors come down until the cars the building rules ask for fit.
- **The ring**: four stretches of corridor, each opening onto the next, so there are two ways from any door to either stair. `egress.travel` measures the shorter way round it.
- **The dwellings**: two across the front and two across the back, each with a corner, of two or three bedrooms by the district's mix where the width takes them; the runs down the two sides are cut as a bar's are. On the ground a lobby two modules wide (4 m), or its least width where that is more, parts the front two.
- **The floors**: 8 to 60 and the district's range, drawn, under the district's height, and under the limits' `tall_height` where the plate covers more of its lot than `tall_coverage_max`; fewer than 8 where the cars the rules ask for would not fit otherwise, which the shipped rules' one per 60 dwellings never brings about on the towers measured.

**Which lots take one.** A lot whose plate exists, whose street side is too narrow for a slab of the slab's full length (36 m of building between 6 m sides, so under 48 m), and whose plate may stand at least 8 floors. Among those lots the district's weights and the lot's own draw decide, as for every archetype. A style's weights are shares of their sum, in 65,536ths, so the tower's weight makes every other archetype's share smaller; on a lot the tower cannot take the others are drawn among themselves in the same proportions but for that rounding, and **a lot whose draw falls on a rounded edge can get another archetype than in the default town**. The plan asks the same function the grammar builds from, so a lot dealt a tower is one it can be built on. **Downtown's lots are at most 44 m wide, so there the width half refuses nothing** and the plate decides alone: with New York's limits it asks for a lot some 38 m wide and 1,280 m² at least. On an island whose downtown lots run to 80 m it refused 106.

**What it gives** with the `new_york_city` limits, at the slab's own weight on the default island at seed 2026: 11 point towers beside 190 slabs. Plates 832 to 924 m² and up to 1.25 : 1, dwellings 6.4 to 7.0 m deep and 8 to 11 a floor, 15 to 28 floors, up to 5 cars; every dwelling is at most 13.4 m from the nearer stair and 27.0 m from the farther. The core is 17 to 18 % of a floor and the tallest is 3.5 times its shorter side: **those two, the dwellings a floor and the cars are what the grammar makes, not what a source asks**. Few lots take one because few are both wide and deep enough. Over 21 seeds, with the archetype outweighing the rest of downtown, 489 stood on the default lots (none on 8 of the islands) and 1,187 on lots to 80 m, and every one passed every validator (measured once, 2026-12-23).

**What it does not do.** It has no base wider than the tower, no balconies and no shops.

**Under rules that are not the shipped ones.** A corridor with no room for a door and 0.15 m each side of it (1.2 m) makes a ring whose stretches cannot open onto each other, so no lot takes a tower then. Two things are not refused: a `unit_depth_min` under the service band and a living room's 4 m gives rooms the fit rule reports, since the plate starts from that depth; a `units_per_elevator` of about 10 or less brings towers down below 8 floors (7 at 10 and 4 at 5, over 89 towers of three seeds) until the cars fit. The plate's own separation test is exact at any length, which a case holds on a plate over 500 m long; `egress.separation`'s validator multiplies the same squares by 2^32 and would pass 64 bits where the stairs stand more than some 460 m apart (by arithmetic, not run).

### The point tower's limits

A regulation's figure is one place's, so none is written into the grammar and none is a default. `engine.city.BuildingRules` has two optional fields for them since its version 2, `tower`, an `engine.city.PointTowerLimits`, and `tower_example`, a name; `Rules::tower` is what they convert to: the storey's area, the two sides and their ratio, the clearance at the side lines, the coverage and the height past which a wider plate may not go, the walk to a stair, the stair's riser, tread and flight, a dwelling's depth, the cars in a hoistway.

- **A limit left out limits nothing.** The building rules' own figures hold beside whatever is set, and the tighter wins.
- **The stair's three are needed**, since the core is drawn from them: `riser_max`, `tread_min` and `flight_width`. **A weight above zero without them is refused**, with a sentence that names the district and the limits that are missing, whether nothing was picked or a set that sizes no stair. A weight too light to come to any share of the style's 65,536ths is refused the same way; with the limits it is taken, and gets no lots. `params_from_schema` and `generate_plan` both ask (`check_tower_limits`), so code, `engine-content city`, a scene and the world meet the same refusal. There is no built-in set to fall back on. At the default weight, which is none, nothing is asked and nothing changes.
- **An island picks them in its parameters**, so a parameter file, `engine-content city`, a plan file and a scene through its plan all can: `"building": {"tower_example": "new_york_city"}`, or the figures in `"tower": {…}`, or both. (`engine-content city params` writes both fields as `null`, which is unset.) **With both, the example comes first and each field given takes its place**, as a table a file gives in part keeps the defaults for the rest. That is how `england` gets the stair it lacks: `{"tower_example": "england", "tower": {"riser_max": 0.18, "tread_min": 0.28, "flight_width": 1.1}}`. A field can replace an example's limit and cannot take it away; an island that wants an example without one of its limits writes the others out.
- **A name that is no example's is refused**, with the names there are, whether or not a district weighs the archetype.
- **A parameter file that sets the weight and picks nothing** is refused, and so is a plan file whose parameters do. No file in the repository sets the weight.
- **Named examples** (`point_tower_example`): `new_york_city`, from that city's zoning resolution and building code and its state's dwelling law, and `england`, from Approved Document B. Each holds only what its own place's publications give. England's sizes no stair, so it is refused alone, and builds towers once a stair is added to it. [The grounding page](../experiments/point-tower-grounding.md) has the clauses and what each example builds. The zoning figures, the dwelling law's and England's were compared with their publishers' pages. **WAITING: New York's stair and its four cars a hoistway have not been compared yet, and are not to be relied on until they have.**
- `convert_tower_limits` checks a set: a number out of range, a coverage without its height, or part of a stair is refused, naming the field. A figure between two of its units goes to the stricter, a maximum down and a minimum up.
- **No validator reads the limits.** They bind when a tower is built, and the cases hold what was built to them; `validate_building` reads the building rules alone, so a building changed afterwards can leave a limit and pass.

**In the key and in the file.** The limits are part of the island, so [the key](#the-plan-as-a-derived-node) covers them: the same island under other limits is another plan with a key of its own, `write_plan_file` writes them, and a plan read back builds its towers. The key hashes the figures an example gives as well as its name, so an example whose figure is changed one day makes a new plan and never finds the old one. **Two things follow for plan files already written.** A plan file of an island that sets neither field carries both as `null`, two lines more than before version 2, under the same key and with the same plan hash; by the schema's rules a build from before version 2 that shares the derived-data folder refuses the members it does not know and makes its plan again. And an example that later gains a limit no longer matches a plan file written under its name: the limit is filled in as the file is read, the key comes out different, and the file is refused because its key does not match its parameters; `engine-content city plan --cache` then makes it again. A changed figure does not do that, since the file's own figures take the place of the example's.

### Joining the grammar's span and bed limits (P26)

P26's change to the same grammar joins this one without a conflict that shows the fault. Two things have to be done by hand, and one failure is open after them:

- `program_width()` there reads `bar_bedroom_cm`, which only `bar()` sets, so every point tower fails its validators. In `point_tower()`, straight after `fit_point_tower` has filled the plate, add `bar_bedroom_cm = limits::bedroom_width_cm(limits::bedroom_sides(r), plate.depth_cm - r.service_band_cm);`.
- The case "city yield: a bed clearance just inside feasible builds only passing buildings" ends by asking for one of every archetype. No default island holds a point tower, so its last loop goes over `city::test::k_shipped_archetypes`.
- **Open**: with that line in, at a `bed_clearance` of 2.6 m, 6 of 89 point towers over three weighted seeds still failed `fit.bed`; at 1.5 and 2.2 m none did (2026-12-23, Clang). No case holds this.

## The occupancy summary

What the NPC routine work will read to give residents homes and jobs (13 §13.2, "Dense NPC simulation"); it is filled at the `Floors` stage and nothing is built on it yet.

| field | what |
|---|---|
| `dwellings`, `dwellings_by_kind[5]` | homes: studios, one-, two- and three-bedroom flats, houses |
| `bedrooms`, `residents` | a studio houses one, a one-bedroom two, a two-bedroom four, a three-bedroom five, a house its bedrooms plus one |
| `workplaces[7]` | jobs by kind — retail, office, industrial, medical, education, civic, transport — a shop's floor area over 25 m², an office's over 10, a hall's over 80 plus its office strip's over 10, a civic department's over 20 |
| `hours` (the file) | the opening hours of each kind of workplace the building has, from the parameters |

Per unit (`BuildingUnit` in the file): its id, floor, kind, rectangle, entry, bedrooms, residents or workplaces and work kind — the record an NPC's home or job points at: *home: lot 8652811, unit 7 (floor 3)*.

## Validators

`validate_plan` and `validate_building`, each appending `Finding`s — the rule, the floor, the subject (a space, unit, lot, block, street or district), what was measured and what it had to be — to a `Report`. They read the description and nothing of how it was made. A building is validated on what its stage has: site and structure at `Massing`, egress and services too at `Floors`, everything at `Rooms`.

| validator | rule | what it guards |
|---|---|---|
| connectivity | `plan.connectivity` | the street graph is one component, and so are its vehicle streets |
| | `plan.dead_end_arterial` | no arterial ends where no other vehicle street continues it |
| blocks | `plan.block_size` | every block's sides are inside its district style's range (whole-superblock parks excepted) |
| parks | `plan.park_share` | each district's parks are at least its style's share of its area |
| | `plan.park_distance` | every dwelling lot is within the walking distance of a park |
| frontage | `plan.frontage` | every lot's front lies on its street's kerb, within the street's kept extent, and the street is not an alley |
| reachability | `reach.room` | every room from its unit's entry, through the unit's doors (and a house's stairs) |
| | `reach.unit` | every unit's entry from the street |
| | `reach.core` | every stair, elevator, corridor and lobby from an entrance |
| egress | `egress.stairs` | two stairs from `two_stair_floors` |
| | `egress.separation` | the farthest two stairs at least `stair_separation` of the footprint's diagonal apart |
| | `egress.travel` | every unit above the ground within `max_travel` of a stair along the corridor |
| daylight | `daylight.window` | every habitable room (living, bedroom, kitchen, shop floor, office, meeting room, department) has a window in an exterior wall |
| fit | `fit.room` | every room meets its semantic's minimum dimensions |
| | `fit.bed` | a double bed and its clearance fit every bedroom |
| | `fit.corridor` | every corridor is as wide as its building's corridor rule |
| services | `services.elevators` | enough elevators for the floors and the units or workplaces above the ground |
| | `services.shaft` | a service shaft reaching every floor of every bar |
| structure | `structure.span` | the structural bays within the structure's span (a frame, a house, a hall) |
| site | `site.setback`, `site.coverage`, `site.height` | the district's setbacks, coverage and height |
| | `site.frontage` | an entrance on the street's facade |

**E18's yield** (`choose_yield_lots`, `measure_yield`, `engine-content city yield`): `count` building lots taken from each archetype in turn in the order the seed ranks them, each generated at `Rooms` and validated; the table counts buildings passing without any finding, units passing (a unit fails with a finding on it or its rooms, or on its building), buildings passing each validator, and failures by rule — by archetype and in all. [E18](../experiments/e18-island-city-yield.md) has the numbers.

## The proxy fragment

`engine-content city fragment --plan <dir> --tile x,z | --district <id> --out <scene.json>` writes an `engine.scene.Scene` of proxy instances and, beside it (`proxy/`, or `--meshes`), the twelve proxy meshes: GLBs of one unit box each (a metre on a side, its bottom face centred on the origin), each its own colour — `massing`, `civic`, `slab`, `exterior_wall`, `interior_wall`, `core`, `window`, `road`, `lane`, `park`, `plaza`, `tree`. Every instance is axis-aligned, a translation and a scale with no rotation, named by its lot and floor. What a building contributes depends on the detail: `massing`, one box; `floors`, a slab a floor and a roof, its cores full height, four facade walls a floor and a glass band along each facade with daylight; `rooms`, every wall of every floor at its thickness and every window at its sill and head instead of the bands. The ground is each street segment and park cut along the tile grid, and trees on a jittered 14 m grid in every park that is not a square, drawn from the park's own seed. A tile defaults to `rooms`, a district to `floors`. The fragment is compact JSON: a district is tens of thousands of instances. `engine-view --scene <fragment>` draws it like any scene (on the owner's machine; nothing here has a GPU).

## LOD policy

`stage_for_distance(distance in tiles)`: **rooms** within 1.5 tiles, **floors** within 6, **massing** beyond. The stages are prefixes of one another — the massing is the same at every stage, and the cores, units and occupancy fixed at `Floors` are the ones `Rooms` fills (a test asserts it per archetype) — so a tile moving between rings refines or coarsens its buildings without changing them. A far tile pays for a footprint and a height; the rooms, walls and openings, which are nearly all of a building's cost ([Performance notes](#performance-notes)), only near.

## Interior cells

P30, first stage, 2026-12-23: a tower's rooms can be made **a floor at a time**, near an observer, instead of all at once ([13 §13.4](../plan/13-reference-consumer-games.md#134-requirements-the-consumers-add-or-sharpen) item 10; `interior.h`, `interior_cells.h`). **Nothing calls it yet, and that is its off switch**: the generator and `tile_proxies` make every building whole as before, and a session that never makes an `InteriorCells` makes no list, no job and no floor.

**What is paid without it.** A tile in the inner ring asks for each building that touches it at `rooms`, whole, and once for every tile it touches, since each tile keeps the proxies anchored in it. Of a building's arrays, `floors`, `units`, `spaces`, `walls`, `openings`, `zones` and `links` grow with its floors and `cores` does not. They live in one reused `Building` for as long as the tile is being made; what stays resident is the proxies, an instance and a scene pair each, twelve triangles a box, plus the renderer's tables' share. Per building of N floors, C cores, S spaces and W walls:

| stage | boxes |
|---|---|
| `massing` | 1 |
| `floors` | at most 9N + 1 + C: a slab, four facade walls and up to four bands a floor, the roof, the cores |
| `rooms` | N + 1 + C + W + its windows |

A floor is tiled by rectangles, so Euler's formula gives its walls from its spaces: 3S + 1, less one for each point where four walls meet. By hand, for the widest slab the default downtown allows — five 6 m bays, 40 floors, some 28 to 33 spaces a floor — that is at most 85 to 100 walls a floor and 3,400 to 4,000 a building, against at most about 370 boxes at `floors`. That is arithmetic on a hypothetical tower. The default island's tallest one, counted by `interior_tests.cpp` on 2026-12-24, agrees with it: 37 floors, 1,123 spaces, 3,353 walls and at most 97 of them a floor, 3,959 boxes at `rooms` against 336 at `floors`; and an observer climbing it with rooms wanted within 6 m has at most 6 floors of rooms at once. No collision, navigation or sound is made per room, so none of those is a cost here.

**A floor is a function of the shell and its index.** The **shell** is the building at `floors`, where every draw is already made: a floor's units draw from the lot's seed, a purpose and an index holding the floor's number, and nothing past that stage draws at all. `Grammar::generate_floor` puts one floor's circulation and units in a building with every `Floor` record and core and nothing on any other floor, and runs the same function over it as the whole building's stage does (`lay_rooms`), so one cannot drift from the other. No draw was re-keyed and no pinned building moved. A unit's number in the building is its number on its floor plus the units below, which is how a flat keeps its name however its floor was made. A floor alone holds no `links` and no `occupancy`: both are the building's, and the shell has them. **A cell** is one floor where units stand on one (`splits_by_floor`: the slabs, the mid-rises, the offices, the civic shells), and the whole building where they do not: a house, whose one unit spans its two or three floors, and a warehouse.

**The states**, and what stands in for a floor whose rooms are not made:

| `FloorState` | 13 §13.4 | what it holds | what is drawn of it |
|---|---|---|---|
| `Proxy` | unloaded | nothing | the facade the `floors` stage draws, from the shell |
| `Planned` | coarse | its outside: exterior walls and windows, 32 bytes a box | those |
| `Built` | active | the floor's description, its outside and its inside walls | all of them |

The slabs, the roof and the cores belong to the building and are drawn whatever its cells are. **Making or letting go of rooms changes nothing seen from the street**: `Planned` and `Built` have the same outside, box for box. A window is an opaque box standing 2 cm proud of a wall with no hole in it, so nothing of the inside is seen through one today, and P31, which gives windows glass, must give `Planned` something to show behind it. What does change to the eye is `Proxy` to `Planned`, a band of glass becoming windows, which is the change a world whose inner ring is 1.5 tiles makes to a whole building today, now a floor at a time. It is moved away from the eye and not hidden: at 96 m a 1.4 m window is about 27 pixels wide in a picture 2,160 rows high over a 60 degree vertical field of view (2160 / (2 · 96 · tan 30°) is 19.5 pixels a metre), against about 220 at 12 m, where a facade of bands kept until the rooms were made would have changed. Every cell `Proxy` is the building's proxies at `floors`, and every cell `Built` its proxies at `rooms`, box for box.

**What the states save is what stays, not what is made.** Where a floor's windows are follows from its rooms, so `Planned` runs the whole floor, keeps its outside and throws the rest away, and `Built` runs the same floor again. A tower approached to `planned_m` therefore has every floor within it made once, spread over jobs, and each floor climbed to made twice; the boxes and the description of the inside are what a floor out of reach does not hold.

**The policy is a function the caller may replace** (`FloorPolicy`): it is handed one building, the observers, the state each cell was last given and the distances, and answers a state and a score per cell. The context pointer is where a door, a lift's destination or a window's view comes in without this module knowing. The default, `nearest_floors`, takes the observers the world's tiles stream around ([sim](sim.md), `ObserverSet`'s positions and weights, passed as spans so this module does not depend on it) and measures to the floor's box in three dimensions, over the observer's weight. The tile ring's ground distance would score every floor of a tower alike. A cell keeps a state until a fraction past its distance, so standing on the line moves nothing.

| Tunable | Default | |
|---|---|---|
| `city.interiors.built_m` | 12 m | rooms within this: three or four storeys either way |
| `city.interiors.planned_m` | 96 m | its own windows within this: one and a half 64 m tiles, `stage_for_distance`'s line for rooms (a world's tiles change at their own ring's radius) |
| `city.interiors.hysteresis` | 0.15 | how far past a distance a state is kept: the tile ring's figure |
| `city.interiors.max_built` | 64 | floors with rooms, over every building; 0 for no limit |
| `city.interiors.floors_per_job` | 8 | floors one job makes; 0 for every one due |

They are choices and not findings; E16 (P37) is what measures them. `interior_tunables` reads them once into an `InteriorParams`.

**The budget is over all the buildings, for any policy.** `InteriorCells` ranks the cells the policy gave rooms by score and keeps the nearest `max_built`; the rest are `Planned`, counted in `stats().refused` and never dropped in silence. A floor that has its place ranks as if it were nearer by the hysteresis, so two floors at the budget's edge are not traded back and forth, and the floor stood on, at distance zero, always comes first.

**Who moves a floor.** `update`, once a frame on one thread, asks the policy, installs what the last job made by swapping arrays, lets go of what is not wanted, and starts at most one job on the efficiency pool for the nearest cells due; the shape is the world's for its tiles ([world](world.md#builds-off-the-frames-thread)). What was let go is freed by the next job, so with a job system a frame neither makes nor frees a floor, and an update allocates nothing whether or not it moves one, but for the first job after an `add`. While a job runs, an update does nothing and counts itself (`waited`). A floor being made when its observer leaves is finished and then thrown away, counted (`discarded`); a building removed while its floors are being made is kept until the job is done with its shell; the destructor waits. With no job system the floors are made where `update` is called, and `settle` runs until nothing is due.

**What a default needs.** None of this is written, and each is owed before a world calls the cells:

- **One owner for a building that several tiles touch.** The state is single already: an `InteriorCells` holds a lot once and refuses it a second time, so two tiles cannot disagree about a floor as long as a world has one of them. The rest is the caller's rule. A box is drawn by the tile it is **anchored** in, as `tile_proxies` cuts them, whatever its cell's state; a building is held from the first tile that touches it to the last one let go, a count this module does not keep (`remove` lets go at once, and called for the first tile to leave it would open a hole in the others); and when a cell's `version` moves, **every tile the building touches is rewritten in the same frame**, because a facade's wall and the windows that replace it are anchored in different tiles, and one rewritten a frame before the other shows both or neither. Those tiles take the shell's frame at one detail too. Today each tile asks for its own ring's detail, so a building across a ring's line is already bands on one side and rooms on the other.
- **An arrival that does not allocate on the frame's thread.** `add` makes the building's cells and grows the lists where it is called, and the first job after it grows the job's own to match. A world calls it from the update that installs a tile, which is the frame's thread, and the frame loop allocates nothing in steady state: the cells must be made with the shell on the tile's job, and the lists reserved from the most cells the ring can hold.
- **A state for less than a floor.** 13 §13.2 has one flat active beside another unloaded; a cell here is a floor, and no door, window or lift is an input yet.
- **The flight and the pictures.** A flight past a street of towers and a climb of one, before and after, for the resident instances, the build time and the pictures at the change from bands to windows.

## Determinism

`city::k_determinism` = `derived`: the plan and every building are content made from the parameters, never state the simulation ticks; what happens to a building afterwards is the persistent store's. And bit for bit on every toolchain: `plan_tests.cpp` pins the default island at seed 2026 (`0x0a734487921d1072`), `building_tests.cpp` one building per shipped archetype on it, `point_tower_tests.cpp` that island with the point tower's weight on and its towers (the plan `0xdd5115731821ab48` under the first set of limits its cases write out and `0xe1deb6a8f158c6c6` under New York's example, the towers `0x7809d49290f9ac83` under either; `0xbb11fa787e5469f7` and `0x6fda3981e83192a6` under England's and a stair; Clang 18 and GCC 13 on one standard library, 2026-12-23, the three plans' to be confirmed under MSVC at the row's build. A plan's hash starts from its key, which covers the limits, so towns that hold the same records under other limits have hashes of their own, and the cases compare such towns by the records themselves), and `apps/engine_content/tests/determinism_tests.cpp` a 1.2 km island's plan on one thread and three, a district's proxy fragment and E18's yield over 70 of its buildings on one thread and three. Taken on Clang 18 (`linux-clang-debug`) and reproduced by GCC 13 (`linux-gcc-release`) on 2026-09-25; the owner's MSVC run is the third toolchain, and until it has passed the numbers are two compilers' agreement on one standard library, libstdc++, which both link; MSVC's will be the second.

## Invariants

Each is a test in `tests/` unless it says otherwise.

- One set of parameters is one plan, bit for bit, on one thread or on a pool of one worker or five beside the caller (`plan_tests.cpp`); one lot is one building, alone or among sixty, on any pool (`building_tests.cpp`).
- Blocks are on land, short of the city limit (greenbelt blocks, short of the mountain); their lots lie inside their buildable rectangles and never overlap; every segment lies on its street's line between two distinct nodes.
- The default island has every district kind, park kind, civic kind, street class and archetype but the point tower, of which it has none; a civic reservation outside a campus is its block's only lot.
- The plan's own validators pass on islands of 900 m, 2 km and 3 km at five seeds.
- A tile's lots are exactly the lots whose closed rectangle touches it; a tile's proxies are the whole plan's restricted to it, materializing a tile twice gives the same proxies, and the tiles together are the whole (every tile of the small island, at massing and at floors).
- Each pin does what the table says, the rest of the plan is what the rules made, and a pin naming nothing refuses the plan.
- The plan file reads back to the same plan; a record changed by a centimetre, or another generator's file, is refused.
- A plan file is a writer's, and its hash is not a MAC: a lot naming a district past the plan's, and a park naming a block or a lot the plan lacks, are refused by name before anything indexes by them (T194, "city plan hostile: a lot's district and a park's block must be the plan's own").
- Every length the plan keeps is an `i32` of centimetres, so the island's lengths (`tile_size`, `greenbelt`, the harbour, `arterial_spacing`, `district_size`), an authored coastline's points and a style's maxima are held to 100 km, twice the largest radius, before they are cast; a NaN or an infinity is refused with them (T198, "city params hostile: a length past 100 km is refused before it becomes centimetres").
- The building rules' lengths, and a room's least width and depth, are held to a range too: a length that rounds to zero centimetres (under 0.005 m) or is over 100 km is refused by the member's name (`building: elevator_width rounds to zero centimetres`), and an area that rounds to zero square centimetres or is over 10^10 m². Both tops are the ones a point tower's limits have, one constant for both (`grid::k_max_length_m`, `grid::k_max_area_m2`). The grammar divides by some of these, a tower's core by the elevator's width and a house's rooms by `max_span_house`, and before the range a width of 0.004 m was taken and ended the process at the first building (P28, "city params hostile: a building rule that rounds to nothing is refused by name", "… past 100 km …"). Inside the range a `module` can still be longer than the arterials' spacing allows; one that snaps them all to one line leaves no block, and `generate_plan` refuses it. The range keeps the arithmetic whole and not every value sensible: a `max_span_house` of a centimetre or two is taken, and a house cut into that many rooms can take a minute or more to make in a debug build.
- A plan file's records stay within 2^24 cm of the centre (the plan's reach: every honest record lies inside its coastline, at most 100 km out), a block's district is the plan's own, and the tile index, which is not hashed, is built after the hash is checked and only once its entries are counted: at most 2^28, the order of the largest honest island's (T198, "city plan hostile: rectangles stay in the plan's reach and the tile index is counted").
- The key is the parameters' and not their spelling.
- Each LOD stage is a prefix of the next; a floor's spaces tile its footprint; every wall parts two different spaces and an exterior wall lies on a facade; openings lie in their walls and zones in their rooms; the footprint lies in its lot.
- With the point tower's weight on, one stands only on a lot the rule admits; each passes every validator and is inside its limits; every dwelling has an outside wall and a window, and its door is within 30 m of both stairs, walked through the doors the building has; the two stairs' doors are at least a third of the plate's diagonal apart; the floors above the first repeat it (`point_tower_tests.cpp`, over every point tower of the island at seed 2026). The coverage, the ratio of the sides and the walk round the ring, which another limit always reaches first on that island, are each held on hand-made lots where it is the one that binds. Every limit binds when it is set and limits nothing when it is not; a weight with no limits that size a stair is refused by name, from code, from a parameter file and from a plan file; a plan made with limits reads back from its file whole; the key holds when a field is unset and moves when one is set; each named example builds the towers pinned for it, `england` with a stair added.
- The occupancy summary counts the units' homes and jobs, and only dwellings have residents.
- Every validator passes a building as generated and fails the same building with what it guards taken away (`validate_tests.cpp`); every plan rule fails on a fixture that breaks it.
- A floor made alone is that floor of the building made whole, and a building put together from its floors, made in any order, has the whole one's hash; its cells' proxies are the building's at `floors` and at `rooms`; `Planned` and `Built` have the same outside; an update that moves nothing allocates nothing, nor does one that moves floors through the job system once its lists have grown, and cells let go leave nothing held (`interior_tests.cpp`).
- The default island's 200 E18 buildings all pass, and the table is the same on any thread count; a limit the grammar does not read when it decides (a 7 m span, a 1.5 m bed clearance) is caught by the validator that guards it.

## Public API

- `domain/city/params.h` — `Params`, `Style`, `Rules`, `TowerLimits`, `point_tower_examples`, `point_tower_example`, `convert_tower_limits`, `fill_tower_limits`, `check_tower_limits`, `Hours`, `Pin`, `default_island_params`, `default_style`, `default_building_rules`, `params_from_schema`, `read_params_file`, `write_params_file`, `to_cm`, `to_step64`, `to_q16`, and the names and parsers of the enumerations.
- `domain/city/plan.h` — `Plan` and its records (`District`, `Street`, `Node`, `Segment`, `Block`, `Lot`, `Park`, `TileEntry`, `Rect`, `TileCoord`), `generate_plan`, `on_land`, `along_mountain`, `tile_key`, `tile_of`, `tile_rect`, `lots_in_tile`, `owner_tile`, `build_tile_index`, `plan_key`, `plan_cache_dir`, `hash_plan`, `lot_seed`, `plan_to_schema`, `plan_from_schema`, `write_plan_file`, `read_plan_file`, `PlanStats`, `plan_stats`, `k_generator_version`.
- `domain/city/building.h` — `Building` and its records (`Floor`, `Core`, `Space`, `Unit`, `Wall`, `Opening`, `Zone`, `Link`, `OccupancySummary`), `Grammar`, `generate_buildings`, `stage_for_distance`, `to_plan`, `footprint_on_plan`, `hash_building`, `building_to_schema`.
- `domain/city/validate.h` — `Finding`, `Report`, `Validator`, `validator_of`, `validator_name`, `validate_plan`, `validate_building`, `choose_yield_lots`, `YieldRow`, `YieldTable`, `measure_yield`.
- `domain/city/fragment.h` — `ProxyMesh`, `Proxy`, `append_building_proxies`, `append_ground_proxies`, `append_district_ground_proxies`, `tile_proxies`, `proxy_position` (the place in f64, what the generator places), `proxy_translation` (the float32 the fragment writes into a scene file's `translation`, an absolute float32 and marked as an ADR-0053 seam until that field is a `worldpos`), `proxy_scale`, `proxy_mesh_path`, `sort_proxies`, `hash_proxies`, `write_proxy_meshes`, `make_fragment`, `write_fragment`.
- `domain/city/interior.h` ([Interior cells](#interior-cells)) — `FloorState`, `FloorRooms`, `InteriorParams`, `interior_tunables`, `cell_count`, `make_cell`, `append_frame_proxies`, `append_cell_proxies`, `FloorQuery`, `FloorWant`, `FloorPolicy`, `nearest_floors`; with `Grammar::generate_floor` and `splits_by_floor` in `building.h`.
- `domain/city/interior_cells.h` — `InteriorCells`, `InteriorStats`, `CellRecord`.
- `domain/city/scene_generator.h` — the placement generator `city` ([Where it attaches](#where-it-attaches)): `k_placement_generator`; its parameters are `engine.city.CityEntry` in `city.schema`.
- `domain/city/city.h` — all of the above, the capability checklist, and `k_determinism`.

**Depends on.** `base`, `containers`, `math`, `hash`, `json`, `schema`, `schemas` (the fragment is an `engine.scene.Scene`), `io`, `log`, `jobs`, `tunables` (the interior cells'), its own `city_schemas`, and `scene_gen` (the registry the generator registers into). **Depended on by** no module: `engine-content` links it where this capability is configured, and engine-view and engine-host for the generator's registrar; the renderer's scene reader and the world's placements consumer find it by name.

## Testing

`tools/dev.ps1 test -Filter city` runs `tests/plan_tests.cpp`, `tests/building_tests.cpp`, `tests/validate_tests.cpp`, `tests/interior_tests.cpp` (the floors, the policy, the budget and the jobs), `tests/point_tower_tests.cpp` and `tests/scene_generator_tests.cpp` (the generator through the registry, the plan written into a `TempDir`; no device, no files but the plan file's round trip in a `TempDir`; the islands in `tests/city_fixtures.h`, the default one at seed 2026 and a 900 m one), `engine-content`'s `city_tests.cpp` (the commands end to end into the test's scratch directory, the cache hit, the refusals) and the city row of its `determinism_tests.cpp`. Benchmarks: `tools/dev.ps1 bench -Filter 'city.*'`.

## Performance notes

Measured 2026-09-25 in this change's cloud session — **not** the development machine: a 4-core Intel Xeon cloud container ("@ 2.10GHz"), `linux-gcc-release`, `--require-quiet`, the header's `machine_state` 0% of the CPU in other processes at both ends, no GPU; two runs, which agreed within 7%. The default island at seed 2026 (7,990 building lots), E18's 200 lots:

| what | median (the second run) |
|---|---|
| the whole plan, one thread (`city.plan/0`) | 7.46 ms (7.97) |
| the same with the lots cut on 4 workers and the caller (`city.plan/4`) | 7.90 ms (8.06) |
| one building at `Massing` (`city.building/0`) | 0.105 µs |
| at `Floors` (`city.building/1`) | 2.8 µs |
| at `Rooms` (`city.building/2`) | 127 µs |
| the validators over one building at `Rooms` (`city.validate`) | 9.2 µs (9.6) |
| a 46-building district's proxies at `Floors` (`city.fragment.district`) | 0.86 ms |

**The two tall blocks beside each other** (`city.building.tall`, 2026-12-23, a 4-core virtual Linux machine at 2.80 GHz, `linux-gcc-release`, **other processes on all of the CPU at both runs, so the times are upper bounds**; every slab and every point tower of the default island with the point tower's weight on):

| at `Rooms` | median (the second run) | dwellings a building, mean | a dwelling |
|---|---|---|---|
| a slab (`/0`) | 0.61 ms (0.66) | 64 | 9.5 µs (10.3) |
| a point tower (`/1`) | 6.05 ms (5.48) | 247 | 24.5 µs (22.2) |

**A point tower costs between about 5 and 10 slabs**, and a dwelling of it 1.4 to 2.6 times a slab's, over seven loaded runs (the table's two gave 9.9 and 8.3; the others 9.1, 8.6, 7.5, 7.2 and 5.5). Load moves the ratio as well as the times, so that is a range of what was read and not a bound; a quiet run is owed. Part of both rows is one scan: the test that keeps a window clear of the doors (`Doors::overlaps`, `src/walls.cpp`) reads every opening of the building for every opening it adds, so the cost grows with the square of a building's openings, whatever its archetype. With that scan skipped on a wall that has no opening yet, tried twice and not kept, every hash stayed and the slab went from 0.66 to 0.39 ms in one try and 0.40 to 0.23 in the other, the point tower from about 5.5 to 2.9 and 3.5 to 1.6. The rest was not taken apart; a tower's floor has more walls, and each door is found by reading its floor's.

**What it says.** A far tile costs nothing: massing is a tenth of a microsecond a building, floors three microseconds, so a whole island at the far ring is milliseconds. **Rooms are 45 times floors** — the walls' sweep, the doors' spanning tree and the windows — so the LOD policy's inner ring is the one to watch, and a tower (whose rooms are its floors times a floor's) is where the per-floor interior cells of 13 §13.4 item 10 will pay rather than materializing a whole tower at once; E16 is the measurement. The pool does not help the plan: cutting lots is a small part of it (the graph, the parks' passes and the districts are sequential), so `--jobs` stays for the building commands. From the release CLI, a district's fragment at `Floors` (`city fragment --district`, one thread, generation and proxies but not the JSON): 794 buildings and 45,263 instances in 10.2 ms, 370 buildings and 70,551 in 15.2 ms; the plan and its file, `city plan`, 12.5 ms.

## What is left open

- **The kits.** A kit in the ruins' socket convention attaches to the walls' centre lines on the module grid; the attachment, the kit's corner and opening members, and a facade's far tier are unbuilt.
- **Furniture and clutter.** Zones exist; the furnisher that fills them by the room's meaning ([07 §7.6](../plan/07-content-pipeline.md#76-procedural-generation-volume-content)) does not.
- **The point tower's weight.** The archetype exists and no shipped district deals it ([the point tower](#the-point-tower)); turning it on moves the default plan, so it waits for the default town to be settled.
- **Courtyards, L-shaped footprints.** A perimeter block's courtyard is the space between lots, not a building's own; footprints are rectangles.
- **The station** is the civic shell's bar of departments with a transport workplace kind, not a concourse.
- **Terrain.** The plan reads the coastline and a mountain axis, not a heightfield; everything stands at y = 0. The island's terrain is the next generator's, and the building bases will ask it for heights the way the ruins ask theirs.
- **Interiors streamed by the tile.** A streamed tile in the inner ring generates its buildings at `rooms` on activation, 127 µs a building ([Performance notes](#performance-notes)); a tile of towers is where the per-floor [interior cells](#interior-cells) will pay. They exist and no world calls them yet, and nothing measures a ring of the city yet.

## Capability contract (ADR-0027)

| Registration point | This capability | Status |
|---|---|---|
| Capabilities it requires | none | stands alone |
| Component and event types | `engine.city`: `IslandParams` and its tables, `PlanFile` and its records, `BuildingFile` and its records, `Occupancy`, the enumerations, in `domain/city/schemas/city.schema` | done |
| Tick scheduler entry | none: nothing ticks; a plan and a building are functions of their inputs | not needed |
| Render-graph passes | none: the proxies are instances the renderer already draws | not needed |
| Scene generators | the placement generator `city` in `scene_gen`'s registry (`src/scene_generator.cpp`; [ADR-0046](../adr/0046-scene-generators-register-themselves.md)): a scene names it with a plan, and the world ring streams a tile's proxies through its per-tile query | done |
| Content-build derived step | `engine-content city plan --cache` writes `ddc/city/<key>/plan.json`; `building`, `fragment` and `yield` read it | done, as a command; a manifest step with the parameters as a document object is next |
| Protocol methods | none yet | not needed |
| Tunables | `city.interiors.*` ([Interior cells](#interior-cells)); every other parameter is the island's, and the island is content | done |
| LOD policy | `stage_for_distance`: rooms within 1.5 tiles, floors within 6, massing beyond; `nearest_floors`, a floor at a time, which no world calls yet | done; the second tested, and called by nothing |
| Determinism | `city::k_determinism` = `derived`, and bit for bit on every toolchain | done |
| Zero cost when unused | nothing calls the module unless `engine-content city` does or a scene names `city`; switched off, it is not linked | done |
| Tests and size table | `tests/plan_tests.cpp`, `tests/building_tests.cpp`, `tests/validate_tests.cpp`, `tests/interior_tests.cpp`, `tests/point_tower_tests.cpp`, `tests/scene_generator_tests.cpp`, `tests/size_table.cpp` (`Lot` 36 bytes, `Block` 72, `Street` 32, `Space` 28, `Wall` 32, `Opening` 20, `Proxy` 32, `CellRecord` 12, …) | done |
| Bench | `bench/city_bench.cpp`: `city.plan`, `city.building`, `city.building.tall`, `city.validate`, `city.fragment.district`; `bench/interior_bench.cpp`: `city.interiors.floor`, `city.interiors.update` | done; nothing measured with the second file yet |
| Removal proof | `ENGINE_WITH_CITY`, off in the minimal build | works |

**Removing it.** `cmake --preset linux-clang-minimal` (or `-DENGINE_WITH_CITY=OFF`) drops the module, its schema library, its tests and its bench; it disappears from `build/<preset>/modules.json` and is listed there under `disabled_capabilities`, and `engine-content city` says the build has no city capability.
