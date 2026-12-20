# The resolve's rise between batch 94 and batch 98 (R410)

2026-12-18, batch 99. The forest session reported the resolve dearer over its camp stream on batch 98's binaries than on batch 94's (roadmap R410: 6.35 ms more at the stream, 2.4 ms looking down on its live pool, one flight a side, the machine's state not recorded). This page is the measurement on a scene of the engine's own, the batch that brought it and the terms it sits in.

## How it was flown

- **The scene**: [`content/test-scenes/pool-under-trees/`](../../content/test-scenes/pool-under-trees/README.md), live-water-hollow's ground and domain with the pond filled at tick 0, a baked reach of brook beside it and eight of the grove's trees, written in forms batch 94's binaries read. Four standing views: the reach and the pool beyond (`camera-stream.json`), down on the pool (`camera-down.json`), the slope inside the live domain with no water in the frame (`camera-dry.json`), and west along the ridge outside the domain (`camera-west.json`).
- **The binaries**: the coordinator's kept copies of each batch's gated install, run where they stand: batch 94 (`c45ec1bb`), 95 (`e48e9105`), 96 (`c4158d1e`), 97 (`74972eb6`), 98 (`14809b9d`). Each binary's first run on the scene compiled its pipelines cold and was thrown away; all shared one derived-data root.
- **The settings**, the owner's: 3840×2160, `--raster rt --shadows rt`, `renderer.gi.mode=bounce` with the guide and the memory, the opacity micromaps, the reconstruction's accumulation on; `--offscreen --audio off`, `--frames 300 --repeat 3 --warmup 240`, `--wait-quiet 20` (a flight waits up to 20 s for a quiet machine and flies either way; the harness then records whether it was quiet).
- **The numbers**: medians over the 900 measured frames of the resolve's pass (`reconstructed.gpu_ms.resolve`, the field the accumulation's records carry) and of the card's span (the reducer also took each run's summary line, 901 records: at most one rank, and its medians differ from the harness's own by up to 0.019 ms); board watts from `nvidia-smi` every half second, the median of the samples at 50 % utilisation or more. Pairs interleaved, batch 94 and batch 98 alternating, three or more a side. A side's figure is the mean of its flights' medians.
- **The machine**: an RTX 5090. Until 22:30 nothing else built or tested (the night's rule); others' CPU 2 to 20 % at a flight's ends, the card 0 to 14 % busy there. The folds after 22:30 ran beside the night's builds; their others' CPU is in the table. Each fold's pair was flown back to back but the water's own pixels' first pair (FP94a at 22:30, FP98a at 22:52).
- **Not quiet, by the harness's own word**: of the 49 timed flights (the cold warm-ups and the two statistics flights aside) the harness called 22 quiet; for the other 27 it printed that its numbers are upper bounds. Table by table below; where a rise rests on flights that were not quiet, its figures are upper bounds and the quiet flights that carry its direction alone are named.
- **The records**: `PAIRS.md` of the coordinator's R410 folder holds the first 14 flights (P1 to P6, D1 to D6, X1 and X2); every flight, those and the rest (X3 to X6, Y1 to Y6, the batch line, the sweeps, the statistics flights, the folds), is a folder of its own under that folder's `flights\`, with its command, its machine state and its records.

## The rise, by view

| view | batch 94 resolve ms | batch 98 | rise | span 94 → 98 | board W 94 → 98 | flights a side | quiet, 94 and 98 |
|---|---|---|---|---|---|---|---|
| the reach and the pool | 4.41 (4.38 to 4.44) | 4.76 (4.70 to 4.80) | **+0.35** (+8 %) | 7.92 → 8.42 | 412 → 400 | 3 and 3 (P1 to P6) | 0 of 3, 1 of 3 |
| down on the pool | 4.67 (4.96 once) | 4.96 | +0.29 (0 against the 4.96) | 9.95 → 10.24 | 413 → 399 | 3 and 3 (D1 to D6) | 2 of 3, 2 of 3 |
| the slope, no water in the frame | 1.988 | 2.181 | **+0.19** (+10 %) | 4.38 → 4.58 | 431 → 420 | 3 and 3 (X1 to X6) | 2 of 3, 2 of 3 |
| outside the domain, no water | 1.636 | 1.809 | **+0.17** (+11 %) | 3.73 → 3.90 | 424 → 414 | 3 and 3 (Y1 to Y6) | 2 of 3, 2 of 3 |

The spread within a side is 0.06 ms or less except down on the pool, where batch 94 read 4.96 once and 4.67 twice (its p95 is 5.05 in every flight there: two modes), and batch 98 4.95 to 4.98 every time. The batch line's B94 and B98 (below, 4.392 and 4.800) fall within the stream's two ranges; they are not in its means.

**Quiet, table by table.** Of these 24 flights the harness called 13 quiet. The other 11 flew beside others' CPU of 4.7 to 20.1 % at their ends (a browser, a launcher; no build, test or other engine process), the card 0 to 12 % busy there (12 % at P5's end). **The stream's rise rests on five flights of six that were not quiet, all three of batch 94's**: its figures are upper bounds, and its direction is carried alone by the quiet pair of the batch line, B94 4.392 and B98 4.800 (+0.41), and by P2 (4.702, quiet). Down on the pool, the slope and outside the domain each have two quiet flights a side, and those alone give the rows' rises: D3 4.672 and D1 4.956 against D2 4.948 and D6 4.981 (the same two modes); X3 and X5 1.99 against X2 and X4 2.18; Y1 and Y3 1.64 against Y2 and Y6 1.80 to 1.81.

**The rise is not the water's alone.** About 0.17 ms of it is paid by a view with no water and no live domain in it, a tenth of that view's resolve; the view with water in it pays twice that. Batch 98 draws about 10 W less at every view, which reads as the card busy for less of the frame rather than hotter (an inference from the watts, not a measurement).

## The batch that brought it

The reach and the pool, one flight each, 21:51 to 21:55. The harness called B94, B97 and B98 quiet and B95 and B96 not (others' CPU 15.3 and 16.5 % at their ends, the card 14 % busy at B96's), so those two are upper bounds:

| batch | 94 | 95 | 96 | 97 | 98 |
|---|---|---|---|---|---|
| resolve ms | 4.392 | 4.406 | 4.402 | 4.442 | **4.800** |
| span ms | 8.030 | 7.812 | 7.899 | 8.083 | 8.441 |

Batches 95 to 97 are batch 94's within 0.05 ms; **batch 98 brought it**, on this view. Batch 97 is one flight on one view, and its +0.05 ms is the size of batch 94's own spread here (0.06): no dry view and no statistics flight was flown on batch 97's binaries. **Batch 97 changed the same module too**: R273's live switch (`k_diagnose_water_live`, `33f2f5168`) is set in the `resolve_diagnose` of every batch 97 and 98 record (8388608) and of none of batch 94's to 96's, and batch 97's binaries compiled the module cold on the shared root (W97, 310 s) where batch 95's and 96's found theirs already made (16 s and 21 s). Batch 98's commits that changed the resolve's sources (`visibility_resolve.slang`, `wet_ground.slang`, `water.slang`, `terrain_material.slang`, `water_refract.slang`, `resolve_half_sun.slang`, `visibility_resolve.h`): W164's four (`a36a089be`, the water's top counted once over a wet bed; `8b0dee567`, each light into a film at its own angle; `5f9d5164a`, a bared pixel traced once; `83f7ba06d`, the top weighed by its share on every body) and R288's (`10c4dca89`, the half pass's sides beside the sun pass, read only under `renderer.shadow.sun_pass`).

## The driver's account of the module

`ENGINE_PIPELINE_STATISTICS=1`, one flight a side, not a timing run ([gfx](../subsystems/gfx.md#what-the-driver-says-a-pipeline-costs)). The scene's module is `visibility_resolve_rt_water_terrain`; batch 94 also made its stochastic twin:

| | batch 94 | batch 98 |
|---|---|---|
| fragment registers | 168 | 168 |
| fragment binary bytes | 5,816,960 | 6,656,256 (+14 %) |
| SPIR-V bytes | 6,397,104 | 7,785,116 (+22 %) |

The registers are the same, so the occupancy is too (R316's page: ten warps of twelve at 168): the rise is not the occupancy's. The program is a seventh larger between batch 94 and batch 98, which is batch 97's change to the module (R273) and batch 98's together: batch 97's module was not measured, so how much of the growth is W164's is not known. Both statistics flights were not quiet, which a count of registers and bytes does not depend on.

## The terms, R316's way

The sweep (`renderer.resolve.sweep=40`, 2,400 frames, the measurement form of the module) on the reach and the pool, two flights a side; each word's saving against its own flight's word 0, averaged over the two:

| term out (word) | saving, batch 94 | batch 98 | 98 less 94 |
|---|---|---|---|
| word 0 (nothing out) | 4.41 ms | 4.52 ms | +0.10 (the form's base) |
| every ray (7) | 1.20 | 1.21 | +0.01 |
| the sun's ray (1) | 0.50 | 0.27 | −0.23 |
| the bounce's read (32768) | 0.90 | 0.82 | −0.08 |
| the layered ground (8192) | 0.32 | 0.36 | +0.04 |
| every material texture (32) | 0.37 | 0.40 | +0.03 |
| the lights loop (64) | 0.04 | 0.04 | 0.00 |
| the water tier (128) | 1.44 | 1.66 | **+0.22** |
| the water's own pixels (131072) | 1.32 | 1.43 | +0.12 |
| the wet ground (262144) | 0.07 | 0.17 | +0.10 |
| the water's pixels, the wet ground and the sea's test (917504) | 1.45 | 1.68 | **+0.22** |
| the water's reflection not traced (1048576) | 0.75 | 0.51 | −0.23 |
| the reflection's hit a constant (2097152) | 0.59 | 0.41 | −0.19 |

**The sweep's spread**: batch 94's two sweep flights differ by up to 0.14 ms in a word's median (word 0: 4.482 and 4.346) and by up to 0.09 ms in a saving (917504: 1.498 and 1.411); batch 98's two agree within 0.01. So the entries of "98 less 94" of 0.10 ms or less (the base, the textures, the layered ground, the lights, the bounce, the wet ground) are within that spread. S94a and S98a were their module's cold first run (330 s and 420 s, against 41 s and 25 s for the second) and were kept, as was each fold's "a" flight below (FW 275 and 335 s, FL 394 and 415 s, FP and FT 92 to 136 s); the first runs thrown away were the warm-ups alone. Each pair agrees with its cold first run within the figures above, so keeping them moved no conclusion. The sweep flights' quiet: S94b and S98b yes, S94a and S98a no.

In the measurement form the water tier and its parts cost 0.22 ms more on batch 98 and the sun's ray and the reflection's trace less (the sun's ray's saving 0.50 → 0.27, the reflection's 0.75 → 0.51 and 0.59 → 0.41: fewer rays on batch 98 at the stream, as W164's "a bared pixel traced once" would give; only the word of every ray, 7, is equal); but that form's own base is only 0.10 ms dearer where the plain module is 0.35 dearer, so the form does not reproduce the plain module's rise and its terms do not divide it. The plain module's terms are read by folding each out at the compile (`renderer.resolve.diagnose=<word>`, R283's way), a pair a side:

| view, term folded out | batch 94 | batch 98 | rise | others' CPU | quiet of four |
|---|---|---|---|---|---|
| the reach and the pool, nothing (above) | 4.41 | 4.76 | +0.35 | 8 to 17 % | 1 of 6 |
| the reach and the pool, the wet ground (262144) | 4.150, 4.155 | 4.472, 4.477 | +0.32 | 2 to 55 % | 3 (FW98b not) |
| the reach and the pool, the water's own pixels (131072) | 3.022, 3.025 | 3.139, 3.138 | **+0.12** | 62 to 85 % (beside the night's builds) | 0 |
| outside the domain, nothing (above) | 1.636 | 1.809 | +0.17 | 5 to 19 % | 4 of 6 |
| outside the domain, the lights loop (64) | 1.567, 1.574 | 1.693, 1.687 | +0.12 | 5 to 17 % (up to 10 other engine processes) | 1 (FL98b) |
| outside the domain, the water tier (128) | 1.388, 1.388 | 1.387, 1.388 | **0.00** | 39 to 97 % (beside the builds) | 0 |

Each pair's two flights agree within 0.007 ms by the reducer's medians (within 0.012 by the harness's own), the loaded ones too: the card's pass is the card's, and a busy CPU moved none of them by more than that. Still, by the rule of [the experiments index](README.md) every fold flown beside the builds is an upper bound, 12 of the 16 fold flights were not quiet, and the 0.25 and 0.42 ms below subtract a loaded fold from quieter flights.

- **With the water tier folded out, a view with no water draws the same resolve on both batches, to the microsecond** (1.388 ms; all four flights beside the night's builds, none quiet: upper bounds that agree within 0.001 ms). Without it the same view costs 0.25 ms on batch 94 and 0.42 on batch 98: a view whose every pixel is dry ground, trees and sky pays for the water tier's code in the module, and batch 98 pays 0.17 ms more of it.
- **The water's own pixels hold two thirds of the rise at the stream** (0.35 to 0.12 with them out): what is left is the dry pixels' share, the same 0.12 to 0.17 the dry views pay (the FP pair flown beside the builds, none of its four quiet).
- **The wet ground's term is not it** (0.32 with it out), and **the lights loop holds 0.05 ms of the dry views' 0.17** (0.12 with it out): `wet_lit`, one Schlick a light on a filmed pixel, is a small part.

## What it is, and what it buys

**On this scene the term is the water tier, and the batch is 98: about 0.17 ms at 4K on every pixel the module draws, water or not, and about 0.35 ms on the view with water in it (the mean of three flights a side, five of the six not quiet, so a bound in neither direction; the one quiet pair, B94 and B98, reads 0.41).** On this scene the rise is a tenth of the resolve and 4 % of the frame's span.

**This scene does not answer the forest's rise.** The row was opened on the forest session's two figures: 6.35 ms more at its camp stream and 2.4 ms more over its live pool. This scene accounts for about 0.35 ms of the first and at most 0.29 ms of the second (0 where batch 94 is in its high mode). The rest, about 6 ms and 2.1 ms, is unexplained: the forest's frame holds its whole staging, its one flight a side recorded no machine state, and the forest's variant of the module was not examined (the driver's statistics above are for this scene's `visibility_resolve_rt_water_terrain`). **The row stays open on the forest's own view.**

**What the measurements exclude, and what they do not.** On the dry views they exclude the rays, the acceleration structures and the cull (the tier's fold keeps every ray on and reads 1.388 ms on both batches), the wet ground, the occupancy (168 registers on both) and the CPU's load. They do not exclude batch 97's own change to the module (R273, above) as part of the program's growth and of the tier's cost, and they do not show the mechanism. At the stream they do not hold the rays equal: the sweep's ray savings moved (above), the sweep form does not divide the plain rise, and the every-ray fold on the plain module (word 7 on `camera-west.json`, FS94a to FS98b) was ended by the night's stop file before it flew. So **W164's code is the leading reading of the cause, not a finding**: the records carry the batch and the tier, not the commit.

What batch 98 put in the water tier is W164's four commits, which mend the light under and through a film of water: a bed under water was drawn 12.8 % too dark (the top's transmissions counted twice), every filmed bank, bared bottom and still waterline went black with the sun down (every light let in at the sun's angle), and the water's sky came in at normal incidence. To do it they added the film's mirror inside the volume tier (`wet_film_mirror`, which traces the water's reflection where the module traces, a second written-out copy of that reflection beside the filmed ground's own), each direct light's own way into the film (`wet_lit`, in the sun's term and twice in the lights loop), and the bed's angles. slangc writes every call out in full ([resolve-cold-compile](resolve-cold-compile.md)), so the module grew by a seventh between batch 94 and 98 (batch 97's change in that too), and the register count and the occupancy did not move, nor, on the dry view, the rays. A dry pixel runs none of the new branches; that what it pays is the larger program and the tests on its way past them is a reading, not a measurement: the fold of the whole tier shows the cost is in the tier, and batch 97's module, which also differs from batch 94's, costs about the same as batch 94's at the stream.

**What the cost buys**, if W164's code is its cause (the leading reading, above), is W164's picture: the water's bed and its films lit at their own angles, the night's waterlines and filmed banks no longer black, a bed under water no longer an eighth too dark. Which of these holds the 0.17 ms is not split here: the fold of the water's reflection alone (`renderer.resolve.diagnose=1048576`) on the dry view, a pair a side, would say whether the second copy is it, and found no place on the card before the night's cut; it is the next flight to make.

**Owed**, each a pair a side on this scene with the kept binaries and the settings above: the fold of the water's reflection alone (`renderer.resolve.diagnose=1048576`) on `camera-west.json`; the every-ray fold (`renderer.resolve.diagnose=7`) on `camera-west.json`, which the stop file ended at 23:26 (FS94a to FS98b of plan 5); batch 97's statistics flight (`ENGINE_PIPELINE_STATISTICS=1`) on `camera-stream.json`, and a batch 97 pair beside batch 94's on `camera-west.json`, which would split the growth and the dry pixels' cost between R273 and W164; and the forest's own view, on its staging, with the machine's state recorded.

No mend was built tonight: the cut that would answer it (one written-out copy of the water's reflection for the film and the tier, or the film's per-light way in only in a module with films) is a shader change the water's reference cases would have to hold, and it wants the forest's view to measure, which tonight's page reserved.

**The owner's question**: on the engine's own test scene, batch 98 (most likely its fix to how light reaches the bed and films of water) made the resolve about 0.17 ms dearer on every 4K view and about 0.35 ms where water is in view (0.41 by the one quiet pair), which is about 0.35 ms of the forest's 6.35 ms rise at its camp stream and at most 0.29 ms of its 2.4 ms over its pool, the rest still unexplained and the row kept open on the forest's own view; for this 0.17 to 0.35 ms only, keep it as it is (the cost stays and nothing else changes), or open a performance row to win it back by making that water code smaller (the picture stays the same, a night's work and a measurement on the forest)?

## The folds R410 owed, batch 97's share, and one call for two traces (R418, 2026-12-19)

**The mend.** `water_pixel_volume` traced the water's reflection twice where the module traces: once
for the top and once inside `wet_film_mirror` for the film over its bed, two written-out copies of
`water_reflection` (the trace and the hit's shading). R418's mend sends both through one `[loop]` over
the two rays (`water_pixel_volume`, with `wet_film_sky` and `wet_film_weigh` beside it): the same rays with the same inputs, the top's first when the top shows
and the film's when the film does, so the picture is the old one by construction, and the film's
mirror is split into its sky and its weighing (`wet_film_sky`, `wet_film_weigh`) so the filmed
ground's own call is the same function as before. A module without rays keeps the old path.

| module (release SPIR-V bytes) | main `f10407662` | with the mend | |
|---|---|---|---|
| `visibility_resolve_rt_water_terrain` (this scene's) | 7,791,944 | 6,741,052 | −13.5 % |
| `…_rt_water_terrain_stochastic` | 8,268,404 | 7,132,136 | −13.7 % |
| `…_rt_water` | 5,482,060 | 4,779,896 | −12.8 % |
| `…_rt_water_stochastic` | 5,958,740 | 5,171,200 | −13.2 % |
| `…_rt_water_ground` | 4,604,048 | 4,077,284 | −11.4 % |
| `…_rt_water_sky` | 978,252 | 802,852 | −17.9 % |
| a water module without rays | | 24 bytes less | |
| every module without water | | the same size | |

The driver's account (`ENGINE_PIPELINE_STATISTICS=1`, TM and TA on `camera-stream.json`): 168
fragment registers on both, the fragment binary 6,656,256 bytes on main (batch 98's figure above, to
the byte) and **5,915,392 with the mend, 1.7 % over batch 94's 5,816,960**. A module without water
compiles none of the changed functions, so a scene with no water runs not one instruction more.

**The flights.** As above: the kept binaries of batches 97, 98 and 99 run where they stand, and
this row's own `msvc-release` builds of main and of the mend (`t-main`, `t-A`) from one folder; three
pairs a side on `camera-west.json` interleaved 97, 98, 99, main, mend, then the two folds 97 and
98, a pair each; three a side on `camera-stream.json`. Each binary's first run cold and thrown
away. Before 22:30 the machine was quiet but for the forest staging loads of R413 between flights
under the same GPU lock; after it, the night's builds.

| view, what is folded | batch 97 | batch 98 | batch 99 | main | the mend | quiet |
|---|---|---|---|---|---|---|
| outside the domain, nothing | 1.745 (1.733 to 1.751) | 1.812 (1.809 to 1.813) | 1.818 | 1.816 | **1.805** (1.803 to 1.807) | 11 of 15 |
| outside the domain, the water's reflection not traced (1048576) | 1.757 | 1.817 | | | | 2 of 4 |
| outside the domain, every ray (7) | 1.664 | 1.630 | | | | 2 of 4 |
| the reach and the pool, nothing | 4.381 (4.188 to 4.489) | | | 4.747 (4.666 to 4.861) | 4.706 (4.597 to 4.923) | 0 of 9 |

(Resolve milliseconds, the mean of the flights' medians; on the dry view the spread within a side
is 0.018 ms or less, and the board drew 410 to 420 W on every flight there.)

- **The reflection's second trace is not the dry view's cost.** With the water's reflection not
  traced at all, batch 98 still pays 0.060 ms more than batch 97 on a view with no water; with every
  ray folded out it pays 0.034 ms *less*. The mend, which takes a seventh of the program away and
  leaves the program 1.7 % over batch 94's, buys 0.011 ms on that view. So the program's size is
  not what a dry pixel pays: the dry view's rise is in the water tier (R410's fold) and needs the
  rays, and it is not the reflection's trace.
- **Batch 97 holds most of the dry view's rise.** Batch 97 reads 1.745 tonight where batch 94 read
  1.636 last night (batch 98 read 1.809 then and 1.812 tonight, so the two nights agree); of the
  0.17 ms R410 measured on this view about 0.11 is batch 97's, which changed the same module (R273's
  live switch, `33f2f5168`), and 0.07 batch 98's. Batch 94 was not flown tonight, so the split rests
  on two nights.
- **At the stream the mend is within the noise**: all nine flights beside the night's builds, the
  medians in two modes (batch 97 4.19 once and 4.47 twice; main 4.67 to 4.86); the p95 is the steady
  figure, 4.65 on batch 97, 5.04 on main and 5.10 with the mend.

**Against the row's acceptance**: the dry view with the mend is 1.805 ms against batch 97's 1.745,
0.06 ms over, which is not within noise (0.018). The wet view's rise against batch 97 is +0.37 ms
on main and +0.33 with the mend, upper bounds all. What is left of the dry view's rise is named by
what it is not: not the reflection's trace, not the program's size, not the registers.

**For the budget scenes**: no budget scene of ours holds a live pool under trees, which is why no gate of batches 95 to 98 saw this. A proposed entry, not added: `pool-under-trees`, the view `camera-stream.json` at 3840×2160 under `--raster rt --shadows rt` with the bounce, its budget batch 98's 4.76 ms resolve and 8.42 ms span with the gate's usual margin.
