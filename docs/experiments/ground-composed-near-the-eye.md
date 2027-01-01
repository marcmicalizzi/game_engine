# Would keeping the ground's composed layers near the eye pay? (R485)

**State, 2026-12-28: the question set out from the code and from figures the tree already holds; a count of texels, built and run on 2026-12-30; nothing timed here.** No design is chosen or drawn up on this page.

- **What it could return.** The layered ground is 0.86 ms of the forest's resolve standing and 0.76 walking (timed). A window of kept texels serves only the pixels inside it: by arithmetic, about 80 % of a level ground's pixels at 16 m round the eye and 18 % at 4 m, so at most about 0.60 ms and 0.14 ms of the walk, before anything is paid for.
- **What it would hold.** From 12 MB (4 m at 8 mm a texel) to 49 GB (32 m at 1 mm), at 12 bytes a texel. The sizes that look like today's ground near the eye are in the gigabytes.
- **What motion refills.** At a slow walk little (230,000 texels a frame at 16 m and 2 mm, 7 % of the pixels served); at the overlook's flight more than the frame's ground pixels. These are averages; [the count](#the-count) has the frames.
- **What time refills.** Nothing the layers read has a clock today. Rain, lying snow and trails, none of them built on the ground, would each change that.
- **What is not known** is the ground's term where it is dearest, on four textured layers. Only a card can say, and the row closes or goes on by it ([below](#what-closes-the-row-and-what-would-open-a-design)).

Every figure below is either one a page of the tree states, given with its page, its line on 2026-12-30 and its kind (**timed**: interleaved or repeated on a card, with what weakens it said beside it; **single flight**; **counted**; **inferred**), or **arithmetic** of this page, shown. The lines it cites, of shaders, sources, schemas and pages alike, are those of the files as they stood on main at `208bb144a` (2026-12-29), and later rows have moved some of them: `visibility_resolve.slang`'s 2456 was at 2587 on 2026-12-31.

## The question, and what was refused before

The resolve composes the terrain's layers at every ground pixel of every frame, from the mask and the layers' textures, though the ground under a pixel is mostly the ground the last frame composed. The question is whether to keep the composed result round the eye and read it.

[ADR-0065](../adr/0065-texture-levels-resident-by-bound-and-feedback.md) refused something near it: pages of **unique texels**, behind a page table, for "unique texels over a world this engine does not have" (l. 40 to 41), and it names two cases that would reopen it: a single unique texture past about 8K a side, "a terrain's own image" (l. 117), and a scene whose textures are mostly unique texels over terrain (l. 122). A window of 16 m at 2 mm is 16,000 texels a side, so by its size it is the first of them. Here the texels are not authored and are on no disk: they would be composed at run time from the tiled layers the scene already has, so the refusal's first reason, that there is nothing to page, does not decide it.

**Its other reasons still bite.** An indirection in every ground sample at 3840 x 2160 is a cost (l. 39 to 40), and any form that keeps only the texels a frame sees needs one. And a composed window *is* unique texels once it exists: it repeats nowhere, so it has the size of its area and not of its tiles, which is [the memory below](#what-a-window-would-hold).

## What the term costs today

All at 3840 x 2160 with traced primaries, traced shadows and the bounce.

| ground | what was taken out | the term, ms | kind | where |
|---|---|---:|---|---|
| the forest, standing | the layered ground | 0.86 of a 9.06 ms resolve | timed, three sweeps | [resolve-in-passes](resolve-in-passes.md), l. 385, 389 |
| the forest, walking | the layered ground | 0.76 of 7.42 | timed, three sweeps; about 0.1 of error | the same, l. 385, 389, 396 |
| the forest, both again | the layered ground | 0.70 standing, 0.78 walking | timed, a later repeat | the same, l. 455 |
| the forest, the water folded out | the layered ground | 1.36 (3.41 less 2.05) | single flights | [the ladder](resolve-build-up-ladder.md), l. 86 to 87 |
| the same, the bounce's read out too | the layered ground | 0.93 | single flights, good to about 0.2 | the ladder, l. 99 |
| masked colour layers, four poses | the layered ground | 0.51, **0.82**, 0.52, 0.48 | timed in one flight a pose, terms interleaved, four frames a word; a scratch build, on a loaded machine | [resolve cost](resolve-cost-2026-11-11.md), l. 104; the method, l. 47 to 61 |
| the same | its layers alone, the mask still read | 0.32, 0.39, 0.21, 0.26 | timed in one flight a pose, terms interleaved, four frames a word; a scratch build, on a loaded machine | the same, l. 105 |
| masked colour layers, R305's stand-in along its path | the layered ground, folded out | 0.49 to 0.60 of 3.0 | timed, three interleaved pairs, on a loaded machine: upper bounds | [resolve-in-passes](resolve-in-passes.md), l. 770 to 778 |

Two readings. **The forest's sweeps are not the row's conditions**: they flew with accumulation on (l. 381), which the row's own measurement leaves off. And **the masked ground is not the ground the row asks about**: its tiles allow four layers, but the layers are colours with no maps and a pixel reads 1.4 to 1.7 of them (l. 88, counted). At its dearest pose about half the term is the mask, the record and the map's frame (0.43 of 0.82, l. 106, from that one flight), which a kept texel would also replace.

The most a window can return is the term, on the pixels it serves. Part of the 1.36 ms is not the ground's work: about 0.4 ms is paid for the ground and the bounce's read sharing one program (the ladder, l. 99), and a kept texel returns that only if the composing code leaves the resolve's program, which a miss that composes in place would forbid.

## What a ground pixel reads

Read off `domain/gfx/shaders/terrain_material.slang`. **These are upper bounds from the code, not counts**: branches skip what has no weight.

1. The root material's own maps at the map's UV (l. 977).
2. The terrain's record, and the mask: a page word and a tile's table word (l. 137, 140), then four weight words and four wetness words a level (l. 166 to 171), over at most two levels: **18 words**.
3. Up to **four layers** where the ground has masks (l. 1014), each its own record (l. 1026). Without masks it is every layer the record holds (l. 1154), eight by the default budget (`schemas/scene.schema` l. 1139), each with its coverage map's read if it has one (l. 1161).
4. For each layer up to **three projections**, by how steep the ground is, and for each projection of a stochastic layer up to **three tiles** (l. 485), a tile under 1/256 of the weight dropped.
5. For each tile place a colour read, a metallic-roughness read that carries the height, and a normal read (l. 510, 518), and a fourth, the normal's variance, where the build stored one (l. 503).

So a flat, stochastic layer is nine reads ([renderer](../subsystems/renderer.md#stochastic-sampling), l. 1747), or twelve with the variance. By arithmetic the bound on a masked ground, and on no other, is 4 layers x 3 projections x 3 tiles = 36 tile places, 108 reads and 144 with the variance, against one texel of about 12 bytes, filtered. **No frame has been counted near that bound**, and the distance between it and the 1.4 to 1.7 layers counted is why the four-layer term has to be flown and not scaled.

What comes out, and so what a texel must keep: the albedo, the roughness, the slope the layers add to the normal, the metallic word (the snow's lobe), the detail mask (the wind sand's share), the porosity the wet shore needs, and the variance flag. It is the list R305 drew for the ground in a pass of its own ([its section](resolve-in-passes.md#the-layered-grounds-registers-and-the-pass-they-do-not-yet-pay-for-r305-2026-12-07)).

## What a window would hold

Arithmetic. A square of the ground's plan, `R` metres each way from the eye, at `s` millimetres a texel, has `n = 2,000 R / s` texels a side and `n²` in all.

**The texel sizes.** The village's building sets are tiled at about a thousand texels a metre ([texture](../subsystems/texture.md), l. 1137), and its ground layers repeat every 1.3 to 2.6 m (its `scene.json`, l. 19 to 37), 790 to 1,580 texels a metre were their sets 2,048 a side, which was not looked up. So 1 mm keeps about what such layers hold, and 2, 4 and 8 mm are its levels. **The radii** stop at 32 m, where a layer's detail starts to fade by default (`detail_near_m`, `schemas/scene.schema` l. 1141).

**The bytes assumed.** 12 a texel: the albedo and the roughness at 8 bits each (4), the slope as two 16-bit numbers (4), the metallic word, the detail mask, the porosity and the flag at 8 bits each (4). It is this page's assumption, and whether 8 bits are enough is not shown. R305's two forms of the same fields are 48 bytes exact and 16 packed, "a shortcut" (the ladder, l. 327): multiply by 4 and by 4/3. A chain of levels under a window adds a third. MB and GB are powers of ten.

| `R` | 1 mm | 2 mm | 4 mm | 8 mm |
|---|---:|---:|---:|---:|
| 4 m | 64 M texels, 768 MB | 16 M, 192 MB | 4 M, 48 MB | 1 M, **12 MB** |
| 8 m | 256 M, 3.07 GB | 64 M, 768 MB | 16 M, 192 MB | 4 M, 48 MB |
| 16 m | 1,024 M, 12.3 GB | 256 M, 3.07 GB | 64 M, 768 MB | 16 M, 192 MB |
| 32 m | 4,096 M, **49.2 GB** | 1,024 M, 12.3 GB | 256 M, 3.07 GB | 64 M, 768 MB |

At R305's 16 bytes the ends are 16 MB and 65.5 GB.

**How fine a texel has to be.** At 3840 x 2160 and a 55° vertical field a pixel spans `z / 2,074.7` across the view at depth `z` (texture.md, l. 478). So a texel of 1, 2, 4 or 8 mm is as wide as a pixel at 2.07, 4.15, 8.30 and 16.6 m, and nearer than that it shows less than the frame could.

**What a window serves.** Take a level camera 1.7 m over flat, bare ground. The ground at depth `z` is `2,074.7 x 1.7 / z = 3,527 / z` rows under the middle of the picture, so the ground fills the lower 1,080 rows from `z` = 3.27 m on, and for a view along the window's axis the picture is narrower than the window at every depth (0.925 `z` each way). The rows nearer than `R` are `1,080 - 3,527 / R`.

| `R` | ground pixels served | of the ground's | of 0.76 ms walking | of 0.86 ms standing |
|---|---:|---:|---:|---:|
| 4 m | 0.76 M | 18 % | 0.14 | 0.16 |
| 8 m | 2.45 M | 59 % | 0.45 | 0.51 |
| 16 m | 3.30 M | 80 % | 0.60 | 0.68 |
| 32 m | 3.72 M | 90 % | 0.68 | 0.77 |

And by the same rows, the ground's pixels that would read a texel wider than themselves: none at 1 mm, 21 % at 2 mm (`(1,080 - 3,527 / 4.15) / 1,080`), 61 % at 4 mm and 80 % at 8 mm.

The last two columns spread the forest's term evenly over a flat ground's pixels. The forest's floor is neither flat nor bare, and which of its ground pixels are near was not counted, so they are ceilings of a stand-in and not a prediction.

**Put together**: a window that serves most of the ground and is seldom coarser than a pixel is 16 m at 2 mm or finer, 3 GB or more. Several windows of growing texels about halve it and do not avoid it (two, of 2 and 4 mm, are 1.65 GB): one that serves each texel size from the depth where it is a pixel wide to twice that is `4 x 2,074.7 = 8,299` texels a side whatever the size, 69 M texels and 826 MB each. What a frame *sees* is a few million texels, tens of megabytes; keeping only those is ADR-0065's indirection again.

## What moves it

**The eye's motion.** Arithmetic: moving by `d` millimetres along an axis brings in `n d / s` texels, `2 R x 10⁶ / s²` a metre. As a **share** of the window it is `d / 2R`, with no `s` in it. The window is a square, so off the axes both parts of a move count: `dx` and `dz` bring in `n² - (n - dx/s)(n - dz/s)`, close to `n (dx + dz) / s`, and two frames share `(1 - dx/2R)(1 - dz/2R)` of it, nothing once either part passes `2R`. A diagonal brings in up to 1.41 times what its length does along an axis.

| texels entering a metre moved along an axis | 1 mm | 2 mm | 4 mm | 8 mm |
|---|---:|---:|---:|---:|
| 4 m | 8 M | 2 M | 0.5 M | 0.125 M |
| 8 m | 16 M | 4 M | 1 M | 0.25 M |
| 16 m | 32 M | 8 M | 2 M | 0.5 M |
| 32 m | 64 M | 16 M | 4 M | 1 M |

The speeds, from the committed paths' keys (distance over the ground between two keys, over their time; averages, since a smooth path runs faster than its average between keys; the last column takes the move's two parts, not its length):

| path, under `content/test-scenes/` | from its keys | a frame | new texels a frame at 16 m, 2 mm |
|---|---|---:|---:|
| `desert-erg/walk-path.json` | 12.2 m in 8 s, 1.5 m/s at 60 a second | 25 mm | 0.23 M |
| `grove/camera-path.json`, its walk | 20.1 m in 6 s, 3.4 m/s at 60 | 56 mm | 0.49 M |
| `streamed-forest/fast-flight.json`, its walk | 27 m in 6 s, 4.5 m/s at 30 | 150 mm | 1.2 M |
| `streamed-forest/camera-path.json` | 566 m in 12 s, 47 m/s at 60 | 786 mm | 8.8 M |
| `desert-overlook/camera-path.json` | 160 m in 3 s, 53 m/s at 60 | 890 mm | 7.5 M |

Against the 3.30 M pixels such a window serves: a walk composes 7 to 36 % as many texels as it saves pixels, and the flights two to three times as many. A flight is mostly higher than the window is wide, so it would keep no such window; it is in the table for a fast case. The worst committed path is not there: `fast-flight.json` crosses at 450 m/s by its own description, 15 m a frame, about 120 M texels along an axis, and the count has it at 131 M. The forest walk the 0.76 ms was timed on is not in the tree (it belongs to the staging outside it), so no figure here is of that walk.

**Everything else.** *Stale* is the right answer to an earlier moment: it can be kept a while and refreshed. *Wrong* is the answer to another question: refreshing does not help.

| what changes | where | a kept texel is |
|---|---|---|
| the shore's wetness: waves, tide, live water | passed in from the resolve, `visibility_resolve.slang` l. 2456 to 2476, by `water_time_s` and `water_tide_phase` (`water_ground.slang` l. 139); applied last, `terrain_material.slang` l. 1209 | **neither**, if the porosity is kept and the wetness is applied after the read; stale every frame if it is kept already wet |
| the scene's and the mask's wetness | one constant (`systems/renderer/src/terrain_materials.cpp` l. 473) and a mask uploaded at the load (`gpu_scene.cpp` l. 4680 to 4686), composed at l. 1132 to 1133 | neither today; stale over the whole window at once when rain wets the ground (W408, not built) |
| snow | a layer's response with fixed grain, its cover from the mask | neither today; stale as it deepens, melts or is trodden (W41 and W238, neither built) |
| trails | a mask region fixed at the load; what a walker presses today is the plants, not the ground | neither today; stale along the trail once the ground takes prints (sand's are W237, snow's W238, neither built) |
| projected decals | none exist (R467, open) | would be stale where one lands; or drawn over the read |
| the wind's ripples | after the material, `visibility_resolve.slang` l. 2576 to 2597 | neither: outside what is kept |
| the hour | no layer reads it: the file names no time | neither |
| dunes that move | the ground's own shape and normal ([terrain](../subsystems/terrain.md), l. 9) | wrong under a kept normal; under a kept slope, wrong only in its projections' shares |
| the pixel's footprint: normal variance into roughness, the mask's level, the snow's and sand's glints, a formation's bands, the layers and tiles a far pixel drops | l. 503 and 1124, l. 1000, l. 752 to 866, l. 703, l. 1030 to 1041 and 495 | **wrong** for a footprint it was not composed at: it needs its own levels, and the glints cannot be kept |
| the ground's level of detail and its steepness | the projections' shares follow the normal and the triangle's plane, l. 980 | **wrong** when the triangle under it changes level; and a steep face has no room in a plan |
| the distance fade of the detail | l. 986, one up to `detail_near_m` | neither inside 32 m at the defaults; wrong beyond |

So today the refill is motion's alone, and what limits a kept texel is what a pixel asks of it. Weather that writes on the ground would change that: a shower would make the whole window stale, 256 M texels at 16 m and 2 mm.

## The count

`systems/world/tests/ground_window_tests.cpp`, no device. It reads nine committed camera paths by the reader every flight uses, steps each at its own frame times, and for each of the sixteen windows above counts the texels two consecutive frames' windows have in common, printing for each path the median and the worst share and the texels that enter. It lives with the world's tests because that suite reads scenes and paths with no device, runs in no queue for the card, and is one test and not parts, so a new file moves no other.

Its asserted cases are true by construction: the same eye twice shares every texel, one texel along an axis shares `(n - 1) / n` exactly, an eye moved further than the window is wide shares none, and a small window agrees with a count texel by texel. **It pins no figure of a recorded path**, and it fails by name if a path is missing. The arithmetic is integers after one floor, so the text is the same from every toolchain.

To read it, build the world's tests and run `build/<preset>/systems/world/engine_world_tests --test-case="*ground window texels*"`.

| path | the eye a frame, median and most | shared at 16 m, median and worst | new texels at 16 m and 2 mm, median and most |
|---|---|---|---|
| `desert-overlook/camera-path.json` | 435 mm, 946 mm | 98.53 %, 96.86 % | 3.74 M, 8.03 M |
| `desert-erg/walk-path.json` | 25 mm, 30 mm | 99.90 %, 99.87 % | 0.24 M, 0.32 M |
| `streamed-forest/camera-path.json` | 667 mm, 902 mm | 97.10 %, 96.04 % | 7.42 M, 10.1 M |
| `streamed-forest/fast-flight.json` | 14,908 mm, 14,982 mm | 48.83 %, 44.87 % | 131 M, 141 M |
| `grove/camera-path.json` | 105 mm, 130 mm | 99.58 %, 99.45 % | 1.07 M, 1.41 M |
| `elder-grove/camera-path.json` | 60 mm, 184 mm | 99.75 %, 99.33 % | 0.62 M, 1.69 M |
| `forest-litter/camera-path.json` | 62 mm, 166 mm | 99.80 %, 99.47 % | 0.51 M, 1.34 M |
| `ground-by-place/camera-path.json` | 458 mm, 1,131 mm | 98.07 %, 96.20 % | 4.92 M, 9.72 M |
| `village/camera-path.json` | 20 mm, 26 mm | 99.93 %, 99.90 % | 0.16 M, 0.26 M |

The figures are the case's own print in `msvc-debug` on 2026-12-30, the shares of the 2 mm window. Each is over a whole path, so a path that walks and flies (`fast-flight.json`) or circles and walks (`grove`) has one line for both. At 16 m and 2 mm the two slow walks bring in 5 and 7 % of the 3.30 M pixels served in the median frame, and no path but the three flights and `ground-by-place` reaches that number in any frame.

**How to read it.** Not by the share. The share is `(1 - dx/2R)(1 - dz/2R)` but for whole texels: 97 % at 16 m for the overlook's fastest segment, by its average, though more texels enter there than the window serves pixels. Read the **new texels a frame** against the ground pixels the window serves.

**What it cannot know, having no device**: which texels a frame samples. It does not know what hides the ground, what is outside the view, or which level a pixel reads.

**Which way it errs.** For motion it is a bound from above, at the texel size it states, for a window kept whole: nothing else enters. A window that composed only what is sampled would compose fewer over a path, but not in every frame: a turn of the head shows texels this count has as held and that window would not have yet. Coarser levels add at most a third. For time it is a bound from below: every refill of the table above comes on top, and it counts none of them.

## What only a card can say

**The layered ground's term on four textured layers**: native 3840 x 2160, traced primaries and shadows, the bounce on, reconstruction and accumulation off, the ground in the frame and out of it by the diagnose word that folds it out (8192, R305's table), standing and walking, three interleaved pairs, on a quiet machine. With it, how many layers a ground pixel reads, and how the ground's pixels lie by distance, since both decide what a window serves.

The ground to fly is the village's (`content/test-scenes/village/scene.json`: four layers a tile, five layers with colour, normal, roughness and height maps), whose path walks at 1.2 m/s before it goes indoors. Whether its tiles hold four layers with weight where the path looks is not shown; if they do not, a scene that does is the first thing to make.

## What closes the row, and what would open a design

A cut of the forest's resolve has been asked for 0.3 ms (resolve-in-passes, l. 483). By that measure:

- **The term is too small**: the four-layer term walking, times the share of the ground's pixels a window serves, is under 0.3 ms. The row closes there, with the figure. On the forest's 0.76 ms a window of 4 m is already under it, and one of 8 m leaves 0.15 ms for everything it costs.
- **It refills too fast**: at a walk the new texels a frame, by the count, reach the ground pixels served. The averages above say they do not at 2 mm and coarser, so this closes the row only if the count disagrees, or once weather writes on the ground.
- **A design is opened** only if the term times the share clears 0.3 ms by more than the read that replaces it and the refill. The read is not free: 16 bytes at each of 8.29 M pixels is 133 MB, about 0.07 ms at the 1.8 TB/s the ladder's line 327 infers with, before any filtering; the refill is not costed at all. The design would then owe answers to three things this page only names: the gigabytes, the levels and the footprint's terms, and steep ground.

**Beside the other rows.** R336 would move the same work into a pass of its own; if that is built, a window replaces the pass's evaluation and not the resolve's, and the term is read again there. R467 would draw marks on the ground, and would gain from a kept texel what it adds to the per-pixel work; W411 would read the ground's material a second time on a narrow band of the things that stand in it, and a kept texel could answer that read. Neither is built.
