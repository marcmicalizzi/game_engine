# The resolve's rise between batch 94 and batch 98 (R410)

2026-12-18, batch 99. The forest session reported the resolve dearer over its camp stream on batch 98's binaries than on batch 94's (roadmap R410: 6.35 ms more at the stream, 2.4 ms looking down on its live pool, one flight a side, the machine's state not recorded). This page is the measurement on a scene of the engine's own, the batch that brought it and the terms it sits in.

## How it was flown

- **The scene**: [`content/test-scenes/pool-under-trees/`](../../content/test-scenes/pool-under-trees/README.md), live-water-hollow's ground and domain with the pond filled at tick 0, a baked reach of brook beside it and eight of the grove's trees, written in forms batch 94's binaries read. Four standing views: the reach and the pool beyond (`camera-stream.json`), down on the pool (`camera-down.json`), the slope inside the live domain with no water in the frame (`camera-dry.json`), and west along the ridge outside the domain (`camera-west.json`).
- **The binaries**: the coordinator's kept copies of each batch's gated install, run where they stand: batch 94 (`c45ec1bb`), 95 (`e48e9105`), 96 (`c4158d1e`), 97 (`74972eb6`), 98 (`14809b9d`). Each binary's first run on the scene compiled its pipelines cold and was thrown away; all shared one derived-data root.
- **The settings**, the owner's: 3840×2160, `--raster rt --shadows rt`, `renderer.gi.mode=bounce` with the guide and the memory, the opacity micromaps, the reconstruction's accumulation on; `--offscreen --audio off`, `--frames 300 --repeat 3 --warmup 240`, `--wait-quiet 20`.
- **The numbers**: medians over the 901 measured records of the resolve's pass (`reconstructed.gpu_ms.resolve`, the field the accumulation's records carry) and of the card's span; board watts from `nvidia-smi` every half second, the median of the samples at 50 % utilisation or more. Pairs interleaved, batch 94 and batch 98 alternating, three or more a side.
- **The machine**: an RTX 5090. Until 22:30 nothing else built or tested (the night's rule); others' CPU 2 to 20 % at a flight's ends, the card 0 to 14 % busy there. The folds after 22:30 ran beside the night's builds; their others' CPU is in the table, and each comparison is a pair flown back to back.

## The rise, by view

| view | batch 94 resolve ms | batch 98 | rise | span 94 → 98 | board W 94 → 98 | flights a side |
|---|---|---|---|---|---|---|
| the reach and the pool | 4.41 (4.38 to 4.44) | 4.76 (4.70 to 4.80) | **+0.35** (+8 %) | 7.92 → 8.42 | 412 → 400 | 4 and 4 |
| down on the pool | 4.67 (4.96 once) | 4.96 | +0.29 (0 against the 4.96) | 9.95 → 10.24 | 413 → 399 | 3 and 3 |
| the slope, no water in the frame | 1.988 | 2.181 | **+0.19** (+10 %) | 4.38 → 4.58 | 431 → 420 | 3 and 3 |
| outside the domain, no water | 1.636 | 1.809 | **+0.17** (+11 %) | 3.73 → 3.90 | 424 → 414 | 3 and 3 |

Every flight is in `PAIRS.md` of the coordinator's R410 folder. The spread within a side is 0.06 ms or less except down on the pool, where batch 94 read 4.96 once and 4.67 twice (its p95 is 5.05 in every flight there: two modes), and batch 98 4.95 to 4.98 every time.

**The rise is not the water's alone.** About 0.17 ms of it is paid by a view with no water and no live domain in it, a tenth of that view's resolve; the view with water in it pays twice that. Batch 98 draws about 10 W less at every view, so the card is busier for less of the frame, not hotter.

## The batch that brought it

The reach and the pool, one flight each, 21:52 to 21:55, quiet:

| batch | 94 | 95 | 96 | 97 | 98 |
|---|---|---|---|---|---|
| resolve ms | 4.392 | 4.406 | 4.402 | 4.442 | **4.800** |
| span ms | 8.030 | 7.812 | 7.899 | 8.083 | 8.441 |

Batches 95 to 97 are batch 94's within 0.05 ms; **batch 98 brought it**. Batch 98's commits that changed the resolve's sources (`visibility_resolve.slang`, `wet_ground.slang`, `water.slang`, `terrain_material.slang`, `water_refract.slang`, `resolve_half_sun.slang`, `visibility_resolve.h`): W164's four (`a36a089be`, the water's top counted once over a wet bed; `8b0dee567`, each light into a film at its own angle; `5f9d5164a`, a bared pixel traced once; `83f7ba06d`, the top weighed by its share on every body) and R288's (`10c4dca89`, the half pass's sides beside the sun pass, read only under `renderer.shadow.sun_pass`).

## The driver's account of the module

`ENGINE_PIPELINE_STATISTICS=1`, one flight a side, not a timing run ([gfx](../subsystems/gfx.md#what-the-driver-says-a-pipeline-costs)). The scene's module is `visibility_resolve_rt_water_terrain`; batch 94 also made its stochastic twin:

| | batch 94 | batch 98 |
|---|---|---|
| fragment registers | 168 | 168 |
| fragment binary bytes | 5,816,960 | 6,656,256 (+14 %) |
| SPIR-V bytes | 6,397,104 | 7,785,116 (+22 %) |

The registers are the same, so the occupancy is too (R316's page: ten warps of twelve at 168): the rise is not the occupancy's. The program is a seventh larger.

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

In the measurement form the water tier and its parts cost 0.22 ms more on batch 98 and the sun's ray and the reflection's trace less; but that form's own base is only 0.10 ms dearer where the plain module is 0.35 dearer, so the form does not reproduce the plain module's rise and its terms do not divide it. The plain module's terms are read by folding each out at the compile (`renderer.resolve.diagnose=<word>`, R283's way), a pair a side:

| view, term folded out | batch 94 | batch 98 | rise | others' CPU |
|---|---|---|---|---|
| the reach and the pool, nothing (above) | 4.41 | 4.76 | +0.35 | 4 to 17 % |
| the reach and the pool, the wet ground (262144) | 4.150, 4.155 | 4.472, 4.477 | +0.32 | 2 to 55 % |
| the reach and the pool, the water's own pixels (131072) | 3.022, 3.025 | 3.139, 3.138 | **+0.12** | 62 to 85 % (beside the night's builds) |
| outside the domain, nothing (above) | 1.636 | 1.809 | +0.17 | 5 to 19 % |
| outside the domain, the lights loop (64) | 1.567, 1.574 | 1.693, 1.687 | +0.12 | 5 to 17 % |
| outside the domain, the water tier (128) | 1.388, 1.388 | 1.387, 1.388 | **0.00** | 39 to 97 % (beside the builds) |

Each pair's two flights agree within 0.007 ms, the loaded ones too: the card's pass is the card's, and a busy CPU moved none of them by more than that.

- **With the water tier folded out, a view with no water draws the same resolve on both batches, to the microsecond** (1.388 ms). Without it the same view costs 0.25 ms on batch 94 and 0.42 on batch 98: a view whose every pixel is dry ground, trees and sky pays for the water tier's code in the module, and batch 98 pays 0.17 ms more of it.
- **The water's own pixels hold two thirds of the rise at the stream** (0.35 to 0.12 with them out): what is left is the dry pixels' share, the same 0.12 to 0.17 the dry views pay.
- **The wet ground's term is not it** (0.32 with it out), and **the lights loop holds 0.05 ms of the dry views' 0.17** (0.12 with it out): `wet_lit`, one Schlick a light on a filmed pixel, is a small part.

## What it is, and what it buys

**The term is the water tier, and the batch is 98: about 0.17 ms at 4K on every pixel the module draws, water or not, and 0.35 ms on the view with water in it.** The forest session's 6.35 ms at its camp stream is not reproduced here (its frame holds its whole staging, and its one flight a side recorded no machine state): on this scene the rise is a tenth of the resolve and 4 % of the frame's span, and it is in the module's code rather than in any ray or any texture read (every ray's term and the textures' are the same on both batches within 0.04 ms in the sweep).

What batch 98 put in the water tier is W164's four commits, which mend the light under and through a film of water: a bed under water was drawn 12.8 % too dark (the top's transmissions counted twice), every filmed bank, bared bottom and still waterline went black with the sun down (every light let in at the sun's angle), and the water's sky came in at normal incidence. To do it they added the film's mirror inside the volume tier (`wet_film_mirror`, which traces the water's reflection where the module traces, a second written-out copy of that reflection beside the filmed ground's own), each direct light's own way into the film (`wet_lit`, in the sun's term and twice in the lights loop), and the bed's angles. slangc writes every call out in full ([resolve-cold-compile](resolve-cold-compile.md)), so the module grew by a seventh, and the register count, the occupancy, the rays and the reads did not move. A dry pixel runs none of the new branches; what it pays is the larger program and the tests on its way past them, as the fold of the whole tier shows.

**What the cost buys** is W164's picture: the water's bed and its films lit at their own angles, the night's waterlines and filmed banks no longer black, a bed under water no longer an eighth too dark. Which of these holds the 0.17 ms is not split here: the fold of the water's reflection alone (`renderer.resolve.diagnose=1048576`) on the dry view, a pair a side, would say whether the second copy is it, and found no place on the card before the night's cut; it is the next flight to make. No mend was built tonight: the cut that would answer it (one written-out copy of the water's reflection for the film and the tier, or the film's per-light way in only in a module with films) is a shader change the water's reference cases would have to hold, and it wants the forest's view to measure, which tonight's page reserved.

**The owner's question**: batch 98's fix to how light reaches the bed and films of water made the resolve about 0.17 ms dearer on every 4K view and 0.35 ms where water is in view; keep it as it is (the cost stays and nothing else changes), or open a performance row to win it back by making that water code smaller (the picture stays the same, a night's work and a measurement on the forest)?

**For the budget scenes**: no budget scene of ours holds a live pool under trees, which is why no gate of batches 95 to 98 saw this. A proposed entry, not added: `pool-under-trees`, the view `camera-stream.json` at 3840×2160 under `--raster rt --shadows rt` with the bounce, its budget batch 98's 4.76 ms resolve and 8.42 ms span with the gate's usual margin.
