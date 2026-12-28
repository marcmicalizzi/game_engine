# perception (domain, capability)

**Purpose.** What a creature or a guard perceived (roadmap S55, [05 §5.15](../plan/05-simulation.md#515-capability-inventory)). This stage is **hearing**: a sound event has a position, a loudness and a propagation budget; it spreads over the navigation [region graph](nav.md#the-region-graph-and-why-a-coarse-tier-exists) as a bounded best-first flood, so a wall between two regions blocks it and a way through carries it (a wall inside one region does not: "What the graph cannot say", below); and the answer is which listeners heard it and how loud. It is gameplay hearing and not the audible mix: the module links no audio module, starts no voice and changes nobody's mix (the audible path is [world_sound](world_sound.md)'s, by octave band; this one is a single figure a listener). Scent, the other half of the plan's row, is roadmap S139 and is not here.

## The model

A sound is `perception::SoundSource`: a place in the navigation mesh's frame, the level one metre from the source, and a budget, the longest path it is followed along. What arrives at a listener is the level less three losses, all taken over the path (`Hearing::level_after`):

| Loss | Law | Default | From |
|---|---|---|---|
| spreading | 20 log₁₀ of the path in metres; nothing inside the first metre | 6.02 dB a doubling | a point source in the open ([the grounding page](../experiments/perception-hearing.md#spreading-and-the-air)) |
| the air | a constant a kilometre | 4.98 dB (`perception.hearing.absorption_cdb_per_km`, 498) | ISO 9613-1's pure-tone coefficient at 1 kHz, 20 °C and 70 %, the figure [world_sound](world_sound.md) pins, computed from a page that reproduces the standard's equations; the standard itself was not read |
| openings | a constant for each opening in the path | 10 dB (`perception.hearing.opening_loss_cdb`, 1000) | **a stated choice**, `SOURCE-OWED`: known from search excerpts of open-window figures only ([the grounding page](../experiments/perception-hearing.md#the-loss-through-an-opening)) |

A listener hears the sound when what arrives is at its threshold or over it. Thresholds and source levels are the caller's data; [the grounding page](../experiments/perception-hearing.md#thresholds-and-levels-a-game-starts-from) has what was read about both.

**Units are integers.** A level is hundredths of a decibel (6000 is 60 dB) and a length is whole centimetres. Every float the graph hands over, a centroid or a position, becomes centimetres in one function, `to_cm` (half away from zero, clamped to ±2³⁰ cm so three squared differences fit 64 bits), and a distance is an exact integer square root (`distance_cm`). The spreading law is a table: 256 steps an octave of 2000 log₁₀, in 2⁻¹⁶ of a unit, built once per `Hearing` with `engine::det::log` ([`core/math/deterministic.h`](../../core/math/include/core/math/deterministic.h)) and never the C library, read with a count of leading zeros and one linear step. It is within 0.4993 of a hundredth of a decibel of the law in double precision from 1 m to 2,000 km (the case prints it; half a unit is the rounding to a whole one), and it never decreases with distance. The first build kept the table in 1/64 of a unit and was 0.571 off: an octave's entry is added once for each power of two in the path, so its rounding was paid up to thirty times over. The air's share is one integer multiply and divide.

**The path is the shortest over the region graph**, counted centroid to centroid from the source's region, with ties in length going to the path with fewer openings. The loudness heard is that path's: a longer way round with fewer doors that would arrive louder is not looked for. A best-first walk needs a cost that adds along a path, and loudness does not (spreading is the logarithm of the whole length), so the walk orders by length, which does, and the losses are taken at the end.

**Where the path is measured, and the error that makes.** Inside the source's own region the straight distance from the source to the listener is used. Beyond it the path is the chain of centroids from the source's region to the listener's, and does not read where in their regions the two stand: `RegionGraph`'s public accessors give a neighbour's centroid, not the portal a traveller crosses at. For a source and a listener in neighbouring regions the path heard is therefore within the two stand-offs (each one's distance from its own region's centroid) of their straight distance, either way; in decibels that is worst for two that stand close together across a border, far from both centroids. **Measured in a case**: 8 m apart across a border of two open 64 m tiles, each 28 m from its centroid, the sound is heard along 64.00 m and arrives **18.06 dB too quiet**. That is the case measured and not the worst there is: 1 m apart across the same border the path is still 64 m, 36.1 dB too quiet by the law. Where both stand at their centroids along one row of tiles the rule is exact: across three borders of an open row, 192 m, the loss is 0.004 dB off the law.

**The error also grows with distance, off the grid's axes.** The graph joins a tile to its four side neighbours and never to a diagonal one, so over open ground a path is the sum of its two legs. At 45 degrees that is √2 times the straight distance at any range: 3.01 dB too quiet by the spreading law, and a budget that reaches 71 m on the diagonal where it reaches 100 m along an axis.

**A budget shorter than the way between two centroids never leaves the source's region.** In open 64 m tiles that way is 64 m, so a footstep with a budget of 30 m is heard by nobody across a tile border, a listener one metre away included. The flood is not `capped` then, and those listeners are counted in `unheard` with the ones that heard too little. Until roadmap S140 a caller either gives every sound a budget of more than a tile's width and lets the thresholds decide, which leaves it too quiet across a border by the figures above, or accepts that where the borders lie decides who hears.

Two things would shrink the first and the third, and neither is in this stage: the portal points in the public neighbour accessor (roadmap S140; nav's public calls were not this row's to change), which would let the first and last legs start and end where the two stand; and smaller tiles. **S140 comes before the first host that resolves footsteps.**

**What the graph cannot say.** A region is one connected component of one tile, and hearing knows nothing finer:

- **A wall inside a region is not there.** Two rooms of one tile that join through a doorway a traveller can walk are one region, so a sound passes from one to the other along the straight line, with no way round and no opening's loss. A house that stands inside a tile is that case. Only a wall that separates two regions blocks. The portal points do not mend it; a path over the polygons for listeners in the source's region (`NavMesh::find_path`) would (roadmap S150).
- **Ground nobody can walk blocks a sound as a wall does.** The graph has no edge over a river, a gorge or a fence, so the far bank is reached by the bridge or not at all. How high the thing in the way stands is not read: a fence blocks as a cliff does.
- **Height is read inside the source's region only.** There the straight distance is taken in three dimensions, and straight through a floor: two storeys of one tile joined by a stair a traveller can walk are one region. Beyond it a path runs from centroid to centroid, so neither how high the source is over its ground nor how high the listener is counts, and `find_region` gives a point far above a tile to one of that tile's regions.
- **Which region a point is in is `find_region`'s estimate**: the region whose box holds the point, and of several the nearest centroid. Where the boxes of two regions of one tile overlap, a listener can be placed on the wrong side of the wall between them.

**An opening** is an edge the graph itself shows to be an off-mesh link (`is_opening`): its two regions are components of the same tile, which no border joins, or lie in tiles that share no border. That is a door or a breach added with `RegionGraph::add_link`. A border edge between neighbouring tiles is never charged, because open ground crosses one every 64 m; so **a link between two neighbouring tiles is not told from their border and is not charged**, and a doorway that is simply a gap in the navigation mesh costs its detour and nothing more when the wall stands between two regions, and nothing at all inside one. Telling those apart needs the portal's width or the link's identity from the graph, the same follow-up.

## The flood

`Hearing::resolve(graph, source, listeners, out)` settles regions in order of path length from the source's region and stops for one of three reasons:

- **the budget**: no region farther than `SoundSource::budget_cm` is entered;
- **the cap**: `HearingConfig::max_visits` (`perception.hearing.max_visits`, 256) regions settled. A flood that stops there with regions inside the budget still waiting says so in `HearingResult::capped`. The regions it did not reach are unheard and their listeners are counted in `unheard`; the cap never bites silently, and `visited` never passes it. On open ground of one region a 64 m tile, 256 is every tile within ten steps of the source (221) and part of the eleventh ring, so a budget of 704 m or more is capped there; the default is a bound on the cost and not a figure from anywhere;
- there is nothing left to reach.

So an event's cost is the regions inside its budget, at most the cap, and never the world's size ("Performance notes" has the measurement).

**Ties, and why the heard set does not depend on the order tiles streamed in.** Regions are settled in order of (path length, openings crossed, tile x, tile y, component within the tile): a total order that names a region by what it is. A region's index in the graph is not that: `RegionGraph` hands indices out in arrival order and reuses freed ones, so the same tile's region has one index in a graph filled in row order and another in one filled backwards (the case checks that it does). The case that holds this was written first and run against a tie-break by index: at a cap of 5 on a 4 × 4 walled field, the forward and backward graphs then heard different sets. With the rule above the three orders (row order, backwards, shuffled with five tiles removed and handed over again) agree on every heard set, loudness, visit count and hash, at five caps from three sources. Ties are the rule on a grid and not the exception: an open field's centroids are 64.00 m apart both ways.

**The rules for the edges** (each a case):

- A source whose position is not finite, or whose tile is not resident, is **refused** (`HearingResult::refusal`): nobody hears it and nothing is walked. `find_region` puts a point of a resident tile in that tile's nearest region, so a source inside a wall is heard from the room beside it.
- A listener whose region is `nav::k_invalid_region`, or an index the graph no longer holds, or that stands in the source's own region at a position that is not finite, is **unheard** and counted in `on_no_region`. A listener's region is the caller's, from `find_region`; a region index a rebuilt tile has since handed to another region is the caller's to refresh (the graph's `revision` says when).
- Every listener handed in is counted exactly once: `heard`, `unheard`, `not_asked` or `on_no_region`. A refused event counts nobody.
- Results are appended to the caller's vector in order of listener id (then loudness, then path, for a caller that hands one id in twice); what the vector already held stays in front.
- A budget under zero reaches nobody.

**Why this shape.** The plan's row asked for a bounded flood over the region graph, and the graph is already there for the coarse navigation tier: a few nodes a tile, kept in step with the tiles by construction, three to four orders of magnitude smaller than the polygons. The alternatives were a ray against the collision world (one ray is line of sight and not hearing: sound goes round corners, and it would make hearing depend on physics), a diffusion over a voxel or tile grid (a field to allocate and advance each tick, where an event that nobody is near should cost nothing), and the audio side's occlusion (derived, per frame, per listener, and not hashed). The flood costs only when a sound is raised, reads a structure that is already resident, and is integers end to end. What it gives up is precision inside a region, stated above. If the portal points become public, the first and last legs change and the pinned hash moves with a sentence saying so.

## The bus

`perception::SoundInbox` (`sound_inbox.h`) is the module's use of the world event bus ([events](events.md)): `attach(bus)` registers the schema type `engine.perception.Sound` (`at`, a world position; `source`; `loudness_cdb`; `budget_cm`; `kind`, the game's own tag, a u64 so that the 56-byte payload has no padding: the bus hashes a payload's bytes, and padding carries whatever memory held) and subscribes to it, and the inbox then holds the tick's sounds in the order the bus delivered them, which is a function of the world. A host resolves them after `EventsIn` and clears the inbox: `source_from(sound, nav_origin)` brings the event's world position into the navigation mesh's frame once, in f64, before anything is narrowed. A tick with no sound delivers nothing and nothing runs. No host makes a bus or an inbox yet, as no host makes a bus for any consumer ([events](events.md#what-is-left-open)); the case drives one by hand.

**Owned data.** `Hearing` owns its config, its spreading table and the flood's scratch (24 bytes a region of the graph's node array, stamped by flood so nothing is cleared between events; it grows when the graph's array does, which is the world streaming in and not an event). `SoundInbox` owns the sounds delivered since its last `clear`. The module owns no world state: the graph is nav's, the listeners and their thresholds the caller's.

**Invariants.** Each is a case.

- The heard set and every loudness are a function of the graph's content, the event and the listeners, and not of the order tiles were handed over.
- `HearingResult::visited` never exceeds `max_visits`, and `capped` is set exactly when the flood stopped there with regions inside the budget left.
- A listener in another region than the source's hears the path round, never the straight line through the wall between them; with the only link removed the far room is silent on the next event. (Inside one region a wall is not seen: "What the graph cannot say", above.)
- Farther is never louder, and an opening never helps.
- `spreading_cdb` is within a hundredth of a decibel of 20 log₁₀ and is the same integers from every compiler (a pinned hash over the table).
- Sixty-four seeded events over a walled 4 × 4 field hash to one pinned value under Clang 18 and GCC 13 (below).
- No listener to ask is no flood.

**Public API.** `include/domain/perception/perception.h` (the stance: `k_phase`, `k_determinism`), `hearing.h` (`PointCm`, `to_cm`, `distance_cm`, `SoundSource`, `source_from`, `Listener`, `Heard`, `HearingConfig`, `config_from_tunables`, `Refusal`, `HearingResult`, `is_opening`, `Hearing`, `hash_heard`, `k_lod_tiers`) and `sound_inbox.h` (`SoundInbox`). The schema type is `engine.perception.Sound` (`schemas/perception.schema`).

**Depends on.** `base`, `containers`, `math`, `hash`, `nav`, `events`, `tunables`, `perception_schemas`. No audio module, by intent.

## LOD policy, determinism stance, and zero cost when unused

**LOD.** A listener carries its tier and `HearingConfig::lod_tiers` says which are asked: LOD0 and LOD1 by default (`k_lod_tiers`). A listener at a farther tier is summarized and not simulated ([05 §5.4](../plan/05-simulation.md#54-lod-tier-assignment)); it is not asked, costs one test, and is counted in `not_asked`. Tier assignment is the scheduler's; the module holds no opinion about which tier a listener is in.

**Determinism: hashed.** The event and the loudness each listener heard enter the sim hash through `hash_heard(seed, source, result, heard)`: the source rounded to centimetres, its loudness and budget, whether it was refused or capped, and each listener heard with its level and path. Everything in it is an integer from `to_cm`, the integer square root and the table, so for the same tiles it is the same on every compiler. The tiles are nav's: their centroids are sums in f32 over Recast's polygons, and nothing in nav pins them across toolchains, so the seeded pin is also the first case that would show them differing. The pinned value, `15814784865016332904` for the seeded case and `4126094554679878209` for the table, is reproduced by `linux-clang-debug`, `linux-gcc-release` and, since 2026-12-28, `msvc-debug`, where the graphs under the seeded case came out the same too. One trap cost a run and is written here for the next seeded case: two draws from a generator as two arguments of one call are evaluated in the compiler's order, and GCC and Clang choose differently, so the first GCC run heard 1836 where Clang heard 1834 with an identical graph. A seeded case draws one number a statement.

**Zero cost when unused.** No sounds, no work: `resolve` runs per event and never per tick, and the bus delivers nothing on a tick with no `Sound`. No listeners asked, no flood. With `ENGINE_WITH_PERCEPTION=OFF`, or `nav` or `events` off, the module, its schema, its tests and its bench leave the build.

**Testing.** `tools/dev.ps1 test -Filter perception`; no driver, no audio, about a second (the worlds are Recast tiles at 0.5 m cells). `tests/hearing_tests.cpp` holds the arithmetic (centimetres, the table against the law and pinned, the air, the tiers, openings, the hash); `tests/hearing_graph_tests.cpp` the cases of the stage over built tiles (the way round through the door; the open field and the spreading law; the cap and the budget; a door's link added and removed; a source and a listener on no region; three tile orders; the pinned hash) with the large-region error measured and the id order; `tests/sound_inbox_tests.cpp` the bus. Benchmarks: `tools/dev.ps1 bench -Filter 'perception.*'`.

**Performance notes.** One `resolve` is a flood plus one pass over the listeners. `linux-gcc-release` at x86-64-v3 on a 4-core Xeon at 2.1 GHz shared with other builds, **not quiet** (others at 54 % of the CPU at the start and 26 % at the end; upper bounds), 64 listeners unless said:

| Row | Regions settled | Median |
|---|---|---|
| `perception.hearing.budget/60` (a 60 m budget in a 12 × 12 tile field) | 1 | 0.84 µs |
| `budget/130` | 13 | 2.95 µs |
| `budget/260` | 41 | 8.44 µs |
| `budget/400` | 83 | 16.67 µs |
| `perception.hearing.world/4` (a 150 m budget from the middle of 4 × 4 tiles) | 11 | 3.49 µs |
| `world/8` | 13 | 4.05 µs |
| `world/12` | 13 | 4.11 µs |
| `perception.hearing.listeners/16` (8 × 8 tiles, a 150 m budget) | 13 | 2.60 µs |
| `listeners/256` | 13 | 9.03 µs |
| `listeners/4096` | 13 | 153.5 µs |

`msvc-release` on the desktop's i9-10980XE, 2026-12-28, was not quiet either (others at 97 % of the CPU at the start and 90 % at the end; upper bounds): `budget` 1.11, 3.84, 10.71 and 20.07 µs, `world` 5.20, 5.24 and 5.83 µs, `listeners` 3.05, 11.87 and 195.7 µs, in the table's order.

By the table, about 0.2 µs a region settled and 35 ns a listener. **The cost follows the budget and not the world**: the same event in 64 and in 144 tiles settles the same 13 regions in 4.05 and 4.11 µs (the 16-tile world is smaller than the budget and settles 11). The hot types are `Listener` (32 bytes) and `Heard` (16), in the size table. The frontier is a binary heap in a `Vector` kept between events, so a flood allocates nothing once its scratch has the graph's length and the heap has held its longest frontier. Nothing here has a budget in the frame yet, since no host calls it; at the cap of 256 a flood is about 50 µs by the rate above, which is the figure to hold a tick's sounds against when one does.

## Not yet

- **Scent** (roadmap S139): the decaying field of the plan's other row.
- **A host.** No host makes a bus, an inbox or a `Hearing`, and nothing registers with the scheduler's table: `resolve` is called by whoever holds the graph and the listeners. Listeners are spans in this stage, with no component type; a `Hearing` component and a `Heard` event raised back onto the bus belong with the first consumer (S53's routine overrides).
- **Portal points and widths** from the region graph (roadmap S140, a follow-up for nav): the first and last legs measured to where the two stand, a border doorway charged as an opening, a link between neighbouring tiles told from their border. It comes before the first host that resolves short sounds ("The model").
- **Walls inside a region (roadmap S150), and sound over ground nobody can walk** ("What the graph cannot say"): neither is mended by S140.
- **One figure for all frequencies.** The air's share is 1 kHz's; a low rumble carries farther and a hiss less far, and the model does not say so.
- **The loudest path.** The shortest path's loudness is heard; a longer way with fewer doors is not searched.

## Capability contract (ADR-0027)

This is a capability: it was added without editing `core/`, `foundation/`, the render graph, the scheduler, or another capability, and it can be removed from the build the same way.

| Registration point | This capability | Status |
|---|---|---|
| Capabilities it requires | `engine_capability_requires(perception nav)`, `engine_capability_requires(perception events)` | declared; off when either is off (configured with `ENGINE_WITH_NAV=OFF`: "perception skipped (it requires nav…)") |
| Component and event types | `domain/perception/schemas/perception.schema`: the `Sound` event; no component in this stage | done |
| Tick scheduler entry | none: a host resolves its inbox's sounds after `EventsIn` (`perception::k_phase`) | not in this stage |
| Render-graph passes | none | not needed: nothing is drawn |
| Content-build derived step | none | not needed: nothing is precomputed |
| Protocol methods | none | not needed |
| Tunables | `perception.hearing.max_visits`, `.absorption_cdb_per_km`, `.opening_loss_cdb`, read by `config_from_tunables` | done |
| LOD policy | `HearingConfig::lod_tiers`, `Hearing::asks()` | done |
| Determinism | `perception::k_determinism` = `hashed`, through `hash_heard` | done; pinned under Clang and GCC |
| Zero cost when unused | no sounds, no work: per event, never per tick | done |
| Tests and size table | `tests/hearing_tests.cpp`, `tests/hearing_graph_tests.cpp`, `tests/sound_inbox_tests.cpp`, `tests/size_table.cpp` (`Listener` 32, `Heard` 16, `SoundSource` 20, the event `Sound` 56, `PointCm` 24, `HearingConfig` 16, `HearingResult` 24) | done |
| Bench | `domain/perception/bench/perception_bench.cpp` | done |
| Removal proof | `ENGINE_WITH_PERCEPTION`, off in the minimal build | configured in `linux-clang-minimal`: the module is skipped and listed under `disabled_capabilities` |

**Removing it.** `cmake --preset msvc-minimal` (or `-DENGINE_WITH_PERCEPTION=OFF`) drops the module, its tests, and its bench; the module disappears from `build/<preset>/modules.json` and is listed there under `disabled_capabilities`. Everything else must still build and pass.
