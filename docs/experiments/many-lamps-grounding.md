# More lamps than a frame's room: the grounding and a staged design

Roadmap R249 (2026-12-09; the Toronto proof of concept's gap G-T25). **Read and derived, nothing
built, run on a device or measured**: this page has the room as the code holds it today and every
reader of a lamp, what arrives with a world tile, what real street lighting asks for and the reach
that follows from the engine's own exposure, what the published many-light methods bound and need,
the three courses the row offers sized from the code's constants, and the stages as rows. No figure
below is a measurement of this row's; where one is quoted it is an earlier row's, named. The
renderer's page has the lamp as it is ([renderer](../subsystems/renderer.md#lamps)), and [lights by
reach](lights-by-reach.md) the grid, the cap and R239's bench at 1,024 and 4,096 lamps that this page
builds on ([more lamps than the room](lights-by-reach.md#more-lamps-than-the-room)).

## The question

A scene can hold more lamps than a frame can light: a city's streets, a hall's ranks of fittings, a
ship's passageways. The frame lights `k_max_lamps` = 256 (`fire.h:126`); a scene file naming 257 is
refused whole; a world tile brings no lamp of the scene file's; so in the proof of concept's three
city tiles 2,978 of 3,199 poles show a glowing lens and light nothing (the row's own text). The row
offers three courses: lamps that arrive with a tile, lamps chosen by reach round the eye without
flickering, and the room grown "now that a pixel no longer pays for it". This page asks what each
costs and fails at, how they compose, and what the first stage is. Nothing in it keys on a city.

## The room today, from the code

**How it was searched.** `Grep` over the tree for `k_max_lamps|k_frame_lights|k_max_fires\b|
k_light_grid_words|k_max_light_cap_rays` (`*.h`, `*.cpp`, `*.slang`, `*.schema`); for
`light_walk_begin|light_count|light_sample\(` over every `*.slang`; for
`ResolveLight|->lights|lights\[|frame_lamps_|fire_lights|add_lamp_lights\(` over `systems/`,
`domain/` and `apps/`; and for `lamp|point light|light_walk|lights` (case-blind) over
`hit_shade.slang`, `gi_cache.slang`, `gi_update.slang`, `water.slang`, `water_refract.slang` and
`volumetrics`' `medium.slang`. Each line cited below was opened. Line numbers are at `bf577905c`.

**The constants.** `k_max_lamps` = 256 (`systems/renderer/include/systems/renderer/fire.h:126`),
`k_max_fires` = 64 (`fire.h:118`), `k_frame_lights` = 2 + 64 + 256 = 322
(`lighting.h:111`), `gfx::ResolveLight` 64 bytes (`domain/gfx/visibility_resolve.h:1135`, its
`static_assert`), `gfx::k_light_grid_words` = 65,536 (`domain/gfx/light_grid.h:40`),
`gfx::k_max_light_cap_rays` = 8 (`visibility_resolve.h:1560`, mirrored at
`visibility_resolve.slang:241`). Two frames in flight in engine-view (`apps/engine_view/flags.h:30`).

**What a pixel pays per lamp today, and what "no longer pays" means.** Before R87 every pixel walked
the whole array: R86 measured a lamp that reaches every pixel at 0.027 ms of a 4K resolve unshadowed
and 0.065 ms with its traced ray (renderer.md, "Lamps", the table: "the shading a third of it and the
shadow ray the rest"). Since
R87 a pixel walks the leading directional lights and then the set bits of its cell in the light grid
(`light_walk_begin` and `light_walk_next`, `domain/gfx/shaders/material.slang:1254` and `:1287`), so
**shading and rays are paid for the lights a pixel's cell lists, not for the room**. What that
structure bounds, and what it does not:

| What | Bound today | By what |
|---|---|---|
| The grid's memory | 65,536 words of cells, 256 KiB a slot and as much of scratch | `k_light_grid_words`; a frame with more lights gets fewer, larger cells, never a light left out |
| Lights a cell lists | none of its own: every light whose grown sphere touches the cell | the cells' size; R239's bench: 6.9 a cell at 256 lamps of 50 m, 32.8 at 4,096, 172 at 4,096 of 195 m |
| Words a pixel scans | `words` = (lights past the leading ones + 31) / 32, every cell alike | the array's count: 11 at 322 lights, 35 at 1,090, 131 at 4,162 — `light_walk_count` reads every word of the cell (`material.slang:1279`) where the cap is compiled in, and `light_walk_next` steps through them |
| Shading a pixel | one `light_sample` a listed light, one BSDF a light that reaches | the lights listed |
| Shadow rays a pixel | `renderer.shadow.light_rays`, 8 (R213's cap), past it the fill; the moon traced besides | `k_max_light_cap_rays` (`visibility_resolve.slang:2437`) |
| Which lamps are shadowed | every one that reaches the pixel, faces it and is not too faint (R115), up to the cap | the rule in renderer.md, "Which lights are shadowed at a pixel" |

So the claim holds for shading and for rays, and **not for the scan**: a bitset cell has one word per
32 lights of the frame, empty or not, so growing the room 16 times grows every pixel's scan 12 times
(11 words to 131), and the grid's fixed room makes the cells 16 times coarser at the same reach
(R239's bench). A shadowed lamp at a pixel costs about 2.4 times an unshadowed one (0.065 against
0.027 ms a screen, R86); under `--shadows csm` and on the tier with no ray queries no lamp is
shadowed.

**Every reader of a lamp, and what it does with lamp 257.**

| Reader | File and line | Lamp 257 today | What bounds it |
|---|---|---|---|
| The scene file's reader | `systems/renderer/src/scene_fire.cpp:129` (`read_scene_lamps`) | refuses the whole file, naming the count | `k_max_lamps` |
| A placed prop's lamp (the dynamic tail) | `scene_fire.cpp:419` (`FireSet::add`), called through `fires_.place` at `scene_renderer.cpp:2230` | counted (`lamps_refused`), not lit, a warning each hand-over (`scene_renderer.cpp:2231`); **the room is filled in the tail's order**, not by distance | `k_max_lamps`, the scene's and the tail's together |
| The frame's fill | `scene_fire.cpp:289` (`add_lamp_lights`), from `scene_renderer.cpp:4116` | never reached: the set holds at most 256 | `min(lamps, k_max_lamps)` and `light_count < k_frame_lights` |
| The slot's light block | `scene_renderer.cpp:4118` (copied by `light_count`); the block's room `k_view_lights` = `k_frame_lights` (`:75`) fixes every offset behind it (`sky_params_offset`, `:199`; the shadow maps' address, `:4134`) | no room | `k_frame_lights` × 64 bytes, 20,608 a slot |
| The light grid's build | `scene_renderer.cpp:230` to `:237` (`light_grid_reaches_all`, `build_light_grid`, `light_grid_culls_at`), into `light_grid_cells_` | not in the array | `k_light_grid_words` |
| The resolve | `domain/gfx/shaders/visibility_resolve.slang:2411` to `:2529` (the walk, the cap's ranking at `:2443`, the one walk at `:2500`) | not in the array | the cell's list; 8 rays |
| The reference path tracer | `domain/gfx/shaders/path_trace.slang:232`, its array from `frame_lighting` (`systems/renderer/src/reference.cpp:239` to `:244`) | **no lamp at all, the first included**: `frame_lighting` writes the stand-in's two or the moon, never a fire or a lamp | `k_frame_lights` (its buffer, `reference.cpp:119`) |
| The reflection's traced hit | `domain/gfx/shaders/hit_shade.slang:257` | no point light: the sun alone | — |
| The bounce's hit | `domain/gfx/shaders/gi_update.slang:220` | no point light: the sun alone | — |
| The water's own shaders | `water.slang`, `water_refract.slang` | no light walk and no `light_sample` in either (the search above); what a water pixel's lamps are inside the resolve was **not traced line by line** | — |
| The medium | `systems/volumetrics/src/volumetrics.cpp:970` | fires only; the frame's lamps are a list the medium is never handed (renderer.md, "Lamps") | `k_max_fires` |
| The cascaded maps | renderer.md, "Lamps" | no lamp is shadowed by them | — |
| The capture channels | **not read**; colour is the resolve's output | — | — |

## Lamps and tiles

**What arrives with a world tile today** ([world](../subsystems/world.md)): the consumers registered
with the ring — a scene's placement generators' instances, the ground provider's tile, a
partitioned document's tile through the materialization driver, and the tile's state in the store.
A generator's instances join the renderer's dynamic tail, and **a prop that declares a lamp is lit
where the tail places it** (`scene_fire.cpp:412`), so a lamp can already come with a tile as a prop's
lamp. What does not come with one is a **scene file's** lamp: those are read once, at the load, into
the fixed set, and refused past 256. And the tail fills the room in the tail's order, so a city whose
generator placed its poles would light the first 256 placed, wherever the eye is.

**What a tile-carried lamp would ask.** Of the tile's content: nothing new where the lamp is a
prop's (the placement already carries it); a lamp table of its own per tile would be a section in a
derived container, whose kinds are append-only (a new kind number, skipped by an older reader, and
a cache key that moves), or a record type with a `materialize` declaration in a partitioned
document. Of the streaming: that the ring holds every lamp the frame's selection could light, which
is a radius, not a ring: **the ring's bands have hysteresis** ([world](../subsystems/world.md),
"Why this shape"), so the set it holds depends on the path that reached the eye, and a lamp lit
because its tile is held would light or not by the walk's history — exactly the pop the row forbids.
The tiles can therefore supply the **candidates** and never decide what is lit: whatever decides must
be a function of the eye's position and the lamps alone, with the ring's outermost radius at least
that decision's radius plus the largest reach plus a tile. Of the frame's set: the same room and
the same rule whichever way a lamp arrived.

**What the far field shows.** Past the room a pole is its emissive lens and nothing else. A real
street seen from afar shows, besides the luminaires: **the pools on the road** (a lit road is
designed to a luminance, so it is seen; below), the **facades and trees** the heads light, a
**sheen or streaks** on a wet road toward each head, and the haze round each lens. The cheap ones to
keep, in order: the pools and the lit facades, which for a lamp and a surface that do not move are a
constant — a far lamp's light on the far ground could be a term baked once per tile (an irradiance
over the ground at a metre or so, unshadowed or shadowed once), read by the far ground's levels and
never walked; then a far lamp lit unshadowed past a distance, which keeps its pool and drops its ray
(the ray is two thirds of its cost, R86). The streaks need the specular term at grazing angles and
the haze the medium, which today takes fires only; neither is cheap.

## The grounding

### Street lighting, and the reach the engine's exposure gives

| Source | Read how | Licence | What is taken |
|---|---|---|---|
| EN 13201-2:2015's lighting classes, as tabled on a luminaire maker's page (Performance in Lighting, "EN 13201-2 2015") | **Secondary**: the maker's page through the fetch tool, whole; the standard itself **not read** | the page's copyright, no reuse licence; only the class values (facts) are taken, cited | M classes (motor traffic), maintained average road luminance 2.0, 1.5, 1.0, 0.75, 0.5 and 0.3 cd/m² (M1 to M6); P classes (pedestrian), average horizontal illuminance 15, 10, 7.5, 5, 3 and 2 lux (P1 to P6) with minima 3 to 0.4 lux; C classes (conflict areas) 50 to 7.5 lux |
| Texas DOT, Highway Illumination Manual, "Spacing of light poles" | Through the fetch tool, whole | no notice on the page (a public agency's manual) | A freeway's poles: 40 ft (12.2 m) poles 220 ft (67 m) apart, 50 ft (15.2 m) poles 270 ft (82 m) apart. A freeway's, so used only as the far end of a pole's spacing |
| FHWA Lighting Handbook (2012), chapter 7 | **Not read** (the site refused the fetch) | — | — |
| Wikipedia, "Street light" | Through the fetch tool, the first 100,000 of 144,567 characters; **its licence footer not read** | not read, so no figure of it is used | — |
| The tree's own street-grid figures | `systems/renderer/bench/lamps_bench.cpp` and [more lamps than the room](lights-by-reach.md#more-lamps-than-the-room) | the repository's | A full cut-off head of 1,910 cd at 9 m, every 35 m on each kerb, streets every 105 m: the Toronto session's cobra heads as R239 recorded them |

**A check of the tree's head against the classes.** One head of 1,910 cd on its axis at 9 m gives
1,910 / 81 = 23.6 lux under it; halfway between two poles 35 m apart (17.5 m out, 19.7 m away,
cos θ = 0.458), at most 1,910 × 0.458 / 387 = 2.3 lux from each, 4.5 lux from the pair — an upper
bound, since a real head's candela at 63° from the nadir is not its axis's. That is a P4 to P3
street; a road lit to a P class has 2 to 15 lux on it.

**The reach from the engine's exposure.** A white Lambertian surface lit by E lux is shown at 1.0 at
the exposure that meters E (`sky_exposure_scale`, `domain/gfx/sky.h`: one sun unit of radiance is
`k_sky_sun_lux` π / (2.5 · 2^EV100) on the display), so a surface of albedo ρ lit by E shows a linear
value **v = ρ E / (2.5 · 2^EV100)**. The offscreen target is 8-bit with the sRGB encode (renderer.md,
"A light too faint to test", and its paragraph on the target's steps), whose first code above black is 1 / 255 through the
curve's linear segment, v = 1 / (255 × 12.92) = 3.0 × 10⁻⁴ (far below the display's shoulder, which
starts at 0.6; the dither spreads a value under a code over neighbouring pixels, so this is where a
light stops showing as a level, not where every trace of it ends; a 10-bit window's first code is
four times lower, which doubles each reach on a facing surface below). So a lamp's light alone
stops showing on a surface where

  **E < E_min = 3.0 × 10⁻⁴ × 2.5 × 2^EV100 / ρ**.

The night's exposure: a fixed one (`--exposure-ev100`; R239's case ran 5 and 7), or the eye's
adaptation (renderer.md, "Exposure: the eye's adaptation"), whose target for a field of luminance L
is `log2(π L (1 + a) / (2.5 a))` with Krawczyk's key `a = 1.03 − 2 / (2 + log10(L + 1))`: a road at
M6's 0.3 cd/m² gives EV100 2.3, at M3's 1.0 gives 3.2, at M1's 2.0 gives 3.8. Taking EV100 3, 5 and
7, and ρ = 1 (the farthest anything can show it) and ρ = 0.1 (a dark surface; **an assumption, not
from a source read here**):

| EV100 | E_min, ρ = 1 | E_min, ρ = 0.1 | reach on a surface facing the head, √(I / E_min), ρ = 1 / 0.1 | reach on the ground from a 9 m head, (I h / E_min)^(1/3), ρ = 1 / 0.1 |
|---:|---:|---:|---|---|
| 3 | 0.0061 lux | 0.061 lux | 561 m (past the 400 m cap) / 177 m | 142 m / 66 m |
| 5 | 0.024 lux | 0.24 lux | 280 m / 89 m | 89 m / 41 m |
| 7 | 0.097 lux | 0.97 lux | 140 m / 44 m | 56 m / 26 m |

(For I = 1,910 cd, the head's axis intensity, which over-states it everywhere off the axis; the
ground's column takes `E ≈ I h / d³`, the far form of `I h / (h² + d²)^{3/2}`, and ignores the cone,
which a full cut-off head closes at the horizontal.) The engine's default rule, 0.05 lux, gives
195 m. **So the reach a head needs is set by the walls that face it, not the road under it**: on the
road its light is under a code past 26 to 142 m, on a facing wall past 44 to 561 m. A road lit to a P
class already has 2 to 15 lux on it from its nearer heads, so a far head's light on it is also under
Weber's 2% (Lightcuts' threshold, [the cap](lights-by-reach.md#the-cap)) once it is under 0.04 to
0.3 lux, which for this head is 80 to 220 m on a facing surface. The author's `reach_m` (40 to 60 m
for a street head, R239's note) is therefore a choice that drops a far wall's light, not a physical
one; a selection round the eye (below) has to be wider than the reach by the distance at which a
lit wall or pool is still seen.

### Lighting a frame from thousands of lights

| Source | Read how | Licence | What it bounds, costs, and needs |
|---|---|---|---|
| Harada, McKee and Yang, "Forward+" (2012); Olsson, Billeter and Assarsson, "Clustered deferred and forward shading" (2012) | **Not read** for this page (R87 read Forward+'s project page, the clustered paper's abstract through a search, and Filament's account, [what was read](lights-by-reach.md#what-was-read)); a developer's blog describing both (A. Ortiz, "A primer on efficient rendering algorithms & clustered shading", 2018) through the fetch tool, whole: **secondary** | the blog states none; nothing of it copied | A list per screen tile (Forward+) or per view-space cluster (tile × exponential depth slice) of the lights whose volume meets it, built each frame on the GPU. **Bounds** the lights a pixel visits to its tile's or cluster's list; **costs** a build each frame and a list's memory; **stable**, being a function of the view; **needs** a view: it serves the camera's pixels only, so a reflection's or a bounce's hit would need its own — the reason R87 chose a grid in the frame's space, which this renderer has |
| Conty Estevez and Kulla, "Importance sampling of many lights with adaptive tree splitting" (2018) | The authors' page through the fetch tool, whole (the abstract); **the paper not read** (its host serves a PDF) | the page states none | A hierarchy over every emitter, each node with its energy, bounds and orientation, walked at each point with one random number toward the clusters predicted to contribute most; split adaptively where a cluster's prediction is poor. **Bounds** a sample's work to the tree's depth; **stochastic**: one or a few lights a pixel by chance, noisy alone |
| Moreau, Pharr and Clarberg, "Dynamic many-light sampling for real-time ray tracing" (HPG 2019) | NVIDIA's publication page through the fetch tool, whole (the abstract); **the paper not read** (PDF only) | the page states none | The same tree kept in real time: two levels, the lower ones refitted, within 6% of a rebuild's error at two orders of magnitude less cost, under 1 ms a frame for thousands of moving lights; with spatiotemporal filtering, thousands of lights with traced shadows in 16.1 ms a frame. **Needs** that filter: the pick is stochastic |
| Bitterli, Wyman, Pharr, Shirley, Lefohn and Jarosz, "ReSTIR" (SIGGRAPH 2020) | The first author's project page through the fetch tool, whole; **the paper not read** (48 MB PDF); the course notes' page (Wyman et al. 2023) lists only a PDF | the pages state none | Candidates resampled per pixel and reused from neighbours and from the previous frame: up to 3.4 million emissive triangles in under 50 ms at 1920 × 1080 with at most 8 rays a pixel; a biased form 35 to 65 times faster at equal error than earlier methods, an unbiased 6 to 60. **Bounds** rays, not lights; **needs** last frame's reservoirs and a reprojection, and is noisy alone |
| Walter et al., "Lightcuts" (2005) | R213's reading ([what was read](lights-by-reach.md#what-was-read)): the abstract and course pages, **the paper not read** | — | A **deterministic** cut through a light tree at each point, each cluster's error bounded by its unshadowed light, refined until every bound is under 2% of the total: a few hundred rays for thousands of lights offline |

**What this renderer has and lacks for each.** It has a grid in the frame's space that any reader
asks with its own point (R87), a deterministic per-pixel cap on rays with Lightcuts' bound (R213),
and a temporal accumulation that is off by default and is not the judge of a frame. **Its rule** —
a picture is judged with no temporal pass behind it, so a frame is right by itself and the same point
picks the same lights every frame (renderer.md, "A cap on the shadow rays a pixel traces") — **rules
out a stochastic pick** (the light tree sampled by importance, ReSTIR) as the default: both settle
only through reuse across frames or neighbours. Whether that rule should bend for a scene of
thousands of lamps is the owner's ([choices](#choices-left-to-the-owner)). What stays inside the
rule: lists by reach (the grid), a deterministic cut (Lightcuts, which the cap already is in its
form), and a selection that is a function of the eye's position alone. A ReSTIR-like path would add,
by estimate, per-pixel reservoirs of about 16 bytes (a light index, a weight sum, a count, a weight)
twice, current and previous: about 265 MB at 3840 × 2160 — an estimate from that layout, not a
figure of the paper's.

### Where this meets the line light (R333, 2026-12-08)

R333's page (2026-12-08, not on `main` when this page was written, so not linked) makes a long fixture one light, a capsule in
the grid and up to `K` = 4 rays a pixel inside the same cap of 8. **For the count** that helps this
row: a platform strip that took a lamp every 20 m (154 lamps over eight stations, of the 256) becomes
one light a strip, so lamps leave the room. **For the grid** the two designs touch the same builder:
R333 adds the capsule's row interval to `build_light_grid`, and this row's later stage changes what a
cell holds (lists for bits); the two are independent in arithmetic (which cells a light marks against
how a cell records it) and can land in either order, the second rebasing onto the first. **For the
rays** a tube spends up to `K` of the cap's eight; how many it takes is R333's open choice, not this
page's. **For the selection** a tube is selected by its capsule's distance to the eye, as a point by
its centre's.

## The design

### The three courses, sized from the code

**A. The room grown.** The array's bytes grow by 64 a lamp a slot, and so does `FrameLighting`
(a member, `frame_lighting_`) and the reference's buffer: `k_frame_lights` 322 → 1,090 at 1,024 lamps
(69,760 bytes a slot) or 4,162 at 4,096 (266,368 bytes a slot). The frame's CPU fill and grid were
measured by R239 (0.31 ms at 1,024 and 0.52 ms at 4,096 lamps of 50 m, upper bounds on a loaded
machine). **What it fails at**: (1) the scan — with bitset cells every pixel reads 35 or 131 words
where it reads 11 today, empty or not; (2) the grid's fixed room — at the 256-lamp grid's resolution
a bitset room for 4,096 is 4 MiB a slot (R239), so at 256 KiB the cells are 16 times coarser and
list 33 to 172 lamps a cell; (3) a room is always too small for the next scene: 3,199 in three
city tiles is already past 1,024, and a city is more than three tiles; (4) **the shadow budget
does not grow with it**: the cap stays 8 rays, so where more lamps reach a pixel the fill's error
(bounded by the untraced lamps' unshadowed light, R213) grows instead. Bytes and the scan are fixed
by a cell that lists indices instead of bits — the indices that reach it, sorted, so the walk is the
array's order and the sum the same sum, sized by the references counted in a first pass and never
overflowing (a frame with more references gets larger cells, today's rule) — at about 7 lamps a cell
at 50 m, 16 bits an index, a few hundred KiB (R239's estimate).

**B. Lamps chosen by reach round the eye.** The scene keeps every lamp (the file's, the tail's) in a
table, and each frame takes the lamps whose centre lies within a distance D of the eye, each at a
weight `w(d)` that is 1 to D − b and falls smoothly to 0 at D. **Stable by construction**: the
weight is a function of the eye's position and the lamp alone, never of the previous frame (no
hysteresis, which would make the frame depend on the path that reached it), so a walk changes a
lamp's light by at most `|dw/dd|` times the eye's step a frame — `1.5 / b` per metre for a smoothstep
— and nothing pops. **Exact where it can be**: a point the camera sees at distance s is lit by lamps
within s + r of the eye, so every point within D − b − r of the eye (r the largest reach) is lit
exactly as with every lamp. **The count**: the lamps within D must fit the room, and a rank rule
(the nearest N) pops a lamp as it changes rank, so D is not chosen per frame: it is **the scene's**,
the largest D for which no eye position finds more than the room within it, counted at the load over
the lamp table on a grid of a tenth of D, and found again when the tail places or removes lamps (a
placement already changes the picture). On R239's street grid (a lamp every 35 m on each kerb,
streets every 105 m: 12 lamps a 105 m block, 1.09 × 10⁻³ a square metre) the room of 256 gives D
of about 270 m, 1,024 about 550 m (π D² × density = room). **What it fails at**: a scene dense in one
place gets a small D everywhere (a downtown sets the suburbs' radius); the fade dims a far pool that
is still seen (the reach table above: a facing wall shows a head's light to 140 to 561 m at a night's
exposure), which is a shortcut by the tree's rules — behind a tunable, off until the owner has
walked it, its error stated as the faded share of the light at the pixels it dims. It costs the CPU
a distance test a lamp a frame (3,199 tests, microseconds) and nothing on the GPU: the grid, the cap
and the walk are unchanged.

**C. Lamps that arrive with a tile.** The tiles supply the table's candidates by residency, and B's
rule decides what is lit, with the ring's outermost radius at least D + r + a tile (above, "Lamps and
tiles"). Alone it fails the row: the ring's hysteresis would make the lit set depend on the path. It
also inherits today's tail rule (the room filled in the tail's order), which B replaces for the
tail's lamps as well.

**How they compose.** C feeds B's table; B keeps the lit set inside the room and stable; A's list
cells let the room grow until D is wide enough that the fade sits where a lamp's light no longer
shows; the cap bounds rays throughout. The far field's baked pools (above) are what lets D stop short
of the horizon.

### Choices left to the owner

- **The selection's rule** (recommended: D fixed per scene from the room and the lamps, a smooth fade
  by the eye's distance). Alternatives: the nearest N each frame with a fade by rank (pops when ranks
  cross); a per-frame D from the count (the same); the ring's residency (path-dependent). Built as one
  function from (table, eye, room) to weights, so another rule replaces it in one place.
- **The cell's form** (recommended: sorted index lists counted in a first pass). Alternative: bits
  with a second-level mask of non-empty words, which keeps today's form and cuts the scan to the
  mask and the set words but keeps the room's words a cell; or bits as they are, with the room
  grown only to 1,024 (35 words a pixel).
- **The room**: 1,024 (recommended: 68 KiB a slot of array; D of about 550 m on the street grid above)
  or 4,096 (260 KiB; the scan needs the lists).
- **Whether a stochastic many-light method may be judged with its temporal pass** for scenes past the
  room (the light tree sampled by importance, ReSTIR): the owner's rule on how a frame is judged,
  which this page does not take.
- **The far field**: the pools baked per tile, lamps unshadowed past a distance, or neither.

### What would measure it (nothing was measured here)

- **The scan's cost and the lists' gain**: R239's bench (`renderer.lamps.frame_cpu.*`) extended to
  list cells for the CPU side, and a 3840 × 2160 flight at the owner's settings of a street-grid
  scene at 256, 1,024 and 4,096 lamps (a fixture the first stage commits), the resolve's median with
  bitset cells against list cells, interleaved, with the board's power, native resolution.
- **The fade's error**: the same scene with every lamp lit (the reference side, at a room big enough)
  against the selection, frame 300 of a held path, pixels past 2 of 255 and the worst.
- **The walk's stability**: a walk along the street, each frame's change at fixed camera samples
  against the bound `1.5 / b` × step × the fading lamps' light.
- **A scene within the room**: lantern-street's variants and the lamp room, the bytes main draws.

## The stages

1. **R352 (M): more lamps than the room lit by reach round the eye.** The file's lamps are no longer
   refused at 257; every lamp, the file's and the tail's, goes into one table; the frame lights those
   within the scene's D at the fade's weight (B), D found at the load and at a tail change; a scene
   whose lamps fit the room selects nothing and fades nothing. Needs nothing open (R87, R213 and R239
   are done). Cases:
   - `lamps: a scene naming 1,000 lamps loads and lights the room by reach` — no device: the frame's
     array is the brute-force selection (every lamp within D at `w(d)`, in the table's order), never
     past the room at any of 200 eyes over the grid, and D the largest that keeps it there;
   - `lamps: a walk past a row of lamps changes a pixel by at most the fade's bound` — on a device,
     the camera held and the selection's centre stepped 0.5 m a frame along 40 lamps (the array built
     by the selection function, as the rigs build arrays by hand): no value of the linear light moves
     between two frames by more than the fading lamps' unshadowed light times `1.5 × 0.5 / b`, plus a
     half's step;
   - `lamps: a scene within the room draws the bytes it drew` — the array `memcmp`-equal to today's
     fill, and on a device the lamp room's frame the same bytes with the selection compiled in;
   - and the tail: 300 placed lanterns past the room, lit by reach and not by the tail's order.
   Size **M**; it can be built beside R333's first stage, which changes how a lamp is read and
   written into the array while this changes which lamps reach the fill: both touch
   `scene_fire.cpp`, so whichever lands second rebases.
2. **R353 (M): the light grid's cells as index lists, then the room grown to 1,024.** The builder
   counts references, then writes each cell's indices in the array's order behind an offset table;
   `light_walk_*` read a cell's list; the room grows; the slot's offsets move with `k_frame_lights`.
   Cases: every case of `light_grid_tests.cpp` under the list form, the walk's order and set the
   bitset's; a scan bounded by the lights listed (a count, on the CPU mirror); lantern-street and the
   lamp room the bytes main draws at 64 and 256 lamps; 1,024 lamps loaded and lit. Needs nothing open;
   beside R352 (both touch the lamps' room, so the second rebases); after R333's grid stage or before
   it. Size **M**.
3. **Later, not proposed with an id**: a tile's lamp table (C) once a city's lamps are a generator's
   or a tiled document's (needs B); the far field's baked pools on the far ground (needs a measure of
   what the fade drops); far lamps unshadowed past a distance; the photometric profile renderer.md
   describes ("What a photometric file would need").
