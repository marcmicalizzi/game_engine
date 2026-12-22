# The resolve built up term by term (R372, 2026-12-10)

The owner's question of 2026-12-10: what does the frame cost with the shading turned off, and what does each term cost as it is turned back on? The answer is a ladder of flights over one binary and one module, each rung one value of `renderer.resolve.diagnose`, and two captures of the card's counters at its ends. It was asked to settle whether the resolve is slow because it is big, and whether a fold made at the driver is a way to make it small. [The pipeline design](pipelines-before-the-first-frame.md) (R374) and [its grounding](pipeline-compile-grounding.md) rest on the figures here.

## Conditions

Batch 90's gated `engine-view` (main `c97b90c5c`), copied out of the tree. The forest staging at the lakeside standing pose, the lake about 23 % of the frame; 3840 x 2160, `--raster rt --shadows rt`, the bounce on, `--no-lights`, offscreen; 600 frames, three repeats a rung, 27 flights between 19:44 and 21:28. A set bit of `renderer.resolve.diagnose` folds a term out **at the driver**, through a specialization constant of the one resolve module, 6,782,888 bytes of SPIR-V. The machine was quiet: 27 to 29 GB of memory free, the card to itself, other processes 6 to 43 % of the CPU. Cold compiles were taken with pipeline statistics on, which lengthens them: the whole one-draw resolve is about 95 s cold without statistics on this machine. The watts column is not quoted: a rung is too short for the card's power reading to settle (the whole frame draws about 420 W).

## The ladder

| Rung | Resolve ms | Registers | Driver binary | Cold compile, statistics on |
|---|---:|---:|---:|---:|
| The floor: decode, reconstruction, constants | 0.28 | 89 | 0.14 MB | 36.9 s |
| Floor and one light term (sun, bounce, sky or foliage) | 0.30 to 1.01 | 96 | 0.16 to 0.21 MB | 38 to 43 s |
| Floor and textures | 0.44 | 128 | 0.23 MB | 39 s |
| Floor and the layered ground | 1.32 | 168 | 0.75 MB | 48 s |
| Everything but water | 3.40 | 168 | 0.89 MB | 51 s |
| Floor and water, no ray | 2.22 | 168 | 4.38 MB | 187 s |
| Floor and water with its rays | 5.64 | 168 | 4.71 MB | 208 s |
| The whole (four flights) | 9.18 to 9.41 | 168 | 5.94 MB | 261 to 319 s for its near neighbours |

1. **The cold compile follows the module the driver is handed, not the pipeline that results.** The floor's pipeline is 0.14 MB of driver binary and still takes 37 s, because the driver digests the whole 6.8 MB module to fold it away. Across the rungs the time is about 37 s fixed plus about 47 s per megabyte of resulting binary. A fold made at the driver cannot make a pipeline quick to create; only a small module can.
2. **Registers reach the cap, 168, as soon as the layered ground is in**, not only with water: the floor 89, any one light term 96, textures 128.
3. **Water is 5.9 ms of the 9.3 and three quarters of the binary**, on under a quarter of the pixels: its surface without rays 1.9 ms, its reflection and refraction rays about 3.4 ms to trace and about 0.6 ms more to shade what they hit. The water tier alone on the bare floor is 4.4 MB of driver binary with no ray and no texture.
4. **No cliff.** Each term costs about the same taken out of the whole as added to the floor, within a few tenths of a millisecond. The one exception seen is the bounce's read: 0.73 ms alone at 96 registers, 1.37 ms inside the land shader at 168.

## The card's counters at the two ends

Two captures by `tools/gpu-pass-metrics.ps1 record -MetricsOnly -MetricSet gb20x-top`, thirty seconds each at one instant every 500 µs, the same pose and settings, 21:30 to 23:09 the same evening on the same quiet machine (27 GB free, others' CPU 11 %). The instruction columns are the requests the SMs' own instruction caches send on to the card's mid-level cache and the ones that miss there too ([bench](../subsystems/bench.md), T341, which put them in the reader the same night; these two were read by a scratch copy that named them first). They are a share of that cache's request throughput, not a hit rate of an SM's own cache. Every figure is the median over a zone's instants and a share of its peak, as the set gives it; the bandwidth beside it is the export's `[GB/s]` column, which holds figures near 1.4e10 and is read here as bytes a second.

**The whole frame** (1,880 of 1,884 frames tied to the records within 0.41 ms):

| Zone | ms a frame | SM issue | Warps in flight | RT core | Instruction requests | Instruction misses |
|---|---:|---:|---:|---:|---:|---:|
| resolve | 9.13 | 15 (12 to 17) | 21 | 16 | 44 (13.8 GB/s) | 21 (6.5 GB/s) |
| trace | 1.71 | 11 | 48 | 73 | 0 | 0 |
| medium | 1.08 | 50 | 34 | 0 | 1 | 1 |
| gi sample | 0.81 | 15 | 36 | 16 | 45 (14.3 GB/s) | 15 (4.6 GB/s) |
| accumulate | 0.76 | 58 | 63 | 0 | 1 | 1 |
| tlas | 0.62 | 20 | 42 | 0 | 1 | 1 |
| gi fold | 0.34 | 12 | 30 | 3 | 16 | 4 |
| motion | 0.18 | 16 | 47 | 37 | 14 | 6 |
| emit | 0.18 | 36 | 54 | 0 | 1 | 1 |
| clas | 0.17 | 41 | 60 | 0 | 2 | 1 |

The resolve's pixel registers are 83 % of the register file and its L2 hit rate 98 %.

**The floor** (diagnose word 123111; the resolve is 0.30 ms there, shorter than the frame's run of pixel warps the reader ties the clocks by, so **the tie is unchecked** and the zones are dealt on the session clock alone): the resolve issues at 42 (29 to 60) with 49 % of the register file and **1 % instruction requests, 0.17 GB/s**. The passes the word does not touch read as they did: gi sample 44 and 12, gi fold 13 and 3, motion 12 and 5, trace 0 with the RT core at 76, accumulate issuing at 55.

What the two say together: **instruction traffic follows the size of the shader a pass runs**. The whole resolve and the bounce's sampling pass, the two largest shaders of the frame, both ask for instructions at about 44 % of the column's peak and both issue at 15 %; the small passes that issue well (the medium, the accumulation, the cluster passes) ask at 1 or 2 %; and the same resolve folded to its floor asks at 1 % and issues at 42. The trace's low issue is a different thing, the RT core at 73 %. This is a correlation across passes and one before-and-after, not yet a cause: the floor also has half the registers and none of the texture and ray waits. The direct test is R290's reference load that grows a shader's code with its registers and reads held equal ([the reference loads](occupancy-reference-loads.md)).

## Between the ends, flown 2026-12-15

The question left open above was whether the land's shader alone is already past what the card fetches cheaply. **It is.** With the whole water tier compiled out, the resolve still asks for instructions at 46 % and misses at 16 %, and it issues on 18 % of its cycles against 16 % with the water in. The water costs the frame 5.8 ms by the work it does; it is not what holds the card's occupancy down here.

**Conditions.** Batch 94's gated `engine-view`, the same staging, pose and settings as above, nine captures of thirty seconds between 18:25 and 20:41, one flight a rung and no repeat. 30 to 31 GB of memory free, the CPU at 3 to 18 % at each start, the card to itself. Milliseconds are the frame record's zones inside the capture. Watts are `nvidia-smi`'s board power outside the capture's window: inside it every flight drew 41 to 53 W more, as [frame waits](frame-waits-on-the-card.md) found in §7, so a capture's own watts are not a rung's.

| Rung (word) | Frame ms | Resolve ms | SM issue | Warps in flight | Instruction requests | Instruction misses | Board W |
|---|---:|---:|---:|---:|---:|---:|---:|
| The whole (0) | 15.68 | 8.97 | 16 | 21 | 45 | 20 | 444 |
| Drawn by class, the fold on (0) | 15.20 | 8.11, and 0.27 of classify | 16 | 22 | 46 | 21 | 455 |
| The reflection traced, its hit a constant (2097152) | 12.70 | 6.15 | 16 | 20 | 40 | 17 | 455 |
| The reflection not traced (1048576) | 11.49 | 5.06 | 18 | 20 | 40 | 17 | 457 |
| Everything but water (128) | 9.88 | 3.30 | 18 | 20 | 46 | 16 | 458 |
| The floor and the water's own pixels, no ray (909415) | 7.97 | 1.57 | 29 | 22 | 11 | 4 | 468 |
| The floor and the wet ground (778343) † | 7.66 | 1.29 | 17 | 12 | 3 | 1 | 442 |
| The floor and the open sea's test (516199) † | 6.87 | 0.29 | 42 | 33 | 1 | 1 | 466 |
| The floor (123111) † | 6.72 | 0.29 | 42 | 31 | 1 | 1 | 471 |

† The tie between the capture's clock and the records' was not checked on these three, whose resolve is too short for the reader's test; the zones are dealt on the session clock alone.

1. **The land's own shader is past the card's instruction caches.** It is 0.89 MB of driver binary, and [the reference loads](occupancy-reference-loads.md) found the GPC's cache missing by 462 KB. On `wind-street` the same word leaves 0.39 to 0.41 MB, (batch 91's binary), and there the resolve asks at 22 %, misses at 1 % and issues on 39 % (25 % with the water in). Two scenes, so a correlation: a resolve issues well where what is left of it is about 0.4 MB, and not at 0.9. (It did not hold on the forest when the land's terms were flown later that evening: [the next section](#the-lands-own-terms-flown-2026-12-15), point 2.) In the reference loads a path grown past both caches took a quarter more cycles for the same work, so fitting them is a bounded gain and not the whole distance to the floor's 42 %.
2. **The reflection is the largest piece of work in the frame: 3.9 ms of the resolve and 4.2 ms of the frame.** Tracing it is 1.1 ms of the resolve and shading what it hits 2.8 ms, as R325's sweep read them (1.11 and 2.66).
3. **The one program costs about half a millisecond for being one.** Drawn by class the frame is 0.48 ms shorter after paying for its classify pass, with the bounce's sampling at the same level on both sides (1.00 and 0.99 ms), and the board draws about 12 W more; R361's four flights of the same evening range over 0.12 ms. The issue rate does not move, because each class's program is still large. The other sign of it: the land's 3.30 ms, what the water's own pixels and the wet ground each add to the floor (1.28 and 1.00) and what the reflection takes out of the whole (3.91) add to 9.5 ms against the whole's 9.0, so the parts are not dearer together than apart. This is one flight a side, standing; the walk was slower by class when it was last flown (R311 has the pairs).
4. **The wet ground waits for something other than its code.** Alone on the floor it is 1.0 ms at 17 % issue with 3 % instruction requests and 12 % of the warp slots in flight against the floor's 31. What it waits for these columns do not say: its L2 hit rate, 66 %, is near the floor's own 57, and no set on this card gives a stall reason.
5. **The open sea's test costs nothing**, in milliseconds here as in bytes on `wind-street`.

## The land's own terms, flown 2026-12-15

Which term of the land's shader takes it past the instruction caches, and does the issue rate follow when that term is out? **The layered ground does it, and the issue rate follows only a little way**: from 19 % to 23, where `wind-street`'s land issues at 39 and the floor at 42.

**Conditions.** The section above's binary, staging, pose and settings, the same evening between 22:16 and 23:00: seven captures of twelve seconds, the whole water tier out of every one (bit 128) and one term more out of each, one flight a rung and no repeat. 32 GB of memory free, the CPU at 6 to 28 % at each start, the card to itself. Watts are outside the capture's window, as above. The first row is the section above's "Everything but water" flown again: its frame is 0.01 ms from that one's, its resolve 0.11 and its issue one point, which is the only measure here of what two flights differ by.

| Out, besides the water (word) | Frame ms | Resolve ms | SM issue (p10 to p90) | Warps in flight | Instruction requests | Instruction misses | Board W |
|---|---:|---:|---:|---:|---:|---:|---:|
| Nothing (128) | 9.89 | 3.41 | 19 (16 to 21) | 20 | 46 | 16 | 459 |
| The layered ground (8320) | 8.41 | 2.05 | 23 (17 to 29) | 25 | 35 | 3 | 478 |
| Every texture and layer (160) | 8.41 | 1.87 | 24 (18 to 30) | 24 | 33 | 1 | 472 |
| The bounce's read (32896) | 8.56 | 2.27 | 15 (14 to 21) | 19 | 48 | 16 | 475 |
| The ground and the bounce's read (41088) † | 7.92 | 1.34 | 18 (14 to 32) | 20 | 25 | 1 | 477 |
| The sun's rays (129) | 9.11 | 2.64 | 23 (18 to 25) | 20 | 50 | 18 | 458 |
| Foliage's optics and the sky's terms (82048) | 9.86 | 2.99 | 19 (16 to 21) | 19 | 42 | 13 | 453 |

† The tie between the clocks was not checked, as above. Compare the resolve and not the frame between rows: the bounce's sampling pass ran between 0.75 and 1.35 ms over the seven, which is its own level moving and not the term.

1. **The layered ground is what overflows the caches.** With it out the misses fall from 16 % to 3, and no other single term that leaves it in moves them by more than 3 points. These flights did not record the binaries; an older text of the module read 0.75 MB whole, 0.38 without the ground, 0.29 without the textures and layers and 0.71 without the bounce's read ([R297's rungs](resolve-in-passes.md#the-rungs)), which is the same order.
2. **Fitting the caches is worth 4 or 5 points of issue here, not 20.** Two scenes had suggested that a resolve issues well once it is about 0.4 MB (the section above, point 1). The forest's land without its ground is about that size and misses at 3 %, and it issues at 23. So the size is one limit of several, and what else holds this resolve is not its code's misses.
3. **The sun's rays hold it by about as much.** Out, they return 0.77 ms and the same 4 points, with the misses where they were.
4. **The bounce's read is dearer for sharing a program with the ground.** It is 1.14 ms with the ground in and 0.71 with the ground out; the ground is 1.36 ms with the read in and 0.93 without it. So about 0.4 ms is paid for the two being together and by neither alone. The ladder at the top of this page found the same from the other end on 2026-12-10: 0.73 ms for the read on the bare floor, 1.37 inside the land's shader. Four single flights make that figure, so it is good to about 0.2 ms.
5. **What a division of the land can return is therefore about 0.4 ms at this stand**, less what carrying the ground's material between two passes costs, which is not measured. The rest of both terms is work that a division keeps.

## What is not here yet

- The driver binaries of the land's rungs on the binary that was flown, and the ground's own parts: its layers' blend, its detail and its projection. The instrument for the parts and the two splits sized from what is measured are [below](#the-layered-ground-by-its-parts) (R384); its flight is owed.
- What holds the land's resolve at 23 % once neither its misses nor the sun's rays do. No set on this card gives a stall reason.
- A class's draw is not a zone of its own, so the classes' figures are read together (R406).

## Reading these numbers on other hardware

One card, the development desktop's, which is near the top of what the engine will run on. The register cap and the instruction store are the card's; the fixed 37 s is this driver and this processor. The ordering of the findings should carry (a fold at the driver does not shorten a compile; a large shader asks more of the instruction path than a small one); the figures do not.

## The compile's seconds by term

R382, batch 92 (2026-12-11, read from logs; nothing flown). **What it asks.** The target is no pipeline over about 5 s cold at the driver, from SPIR-V ([the design](pipelines-before-the-first-frame.md)). R373 found the pixel class the wrong cut for that ([a class in a module of its own](resolve-in-passes.md#a-class-in-a-module-of-its-own)): the ground by its own module compiles in 17.0 s against 17.5 by the constant. So which cut does reach 5 s? Every rung above created its resolve pipeline cold, and the creations were logged (`pipeline created shader=... spirv_bytes=... ms=... from_cache=...`). This section reads them for seconds, beside R373's contained creations and two earlier cold loads of the forest, and asks what the seconds follow.

### What each number is

| Source | What was read | Conditions | Kind |
|---|---|---|---|
| The ladder's 27 flights (2026-12-10) | each flight's `err.log`, `command.txt` and summary | the forest staging loading at 3840 × 2160; one module of 6,782,888 bytes of SPIR-V folded by the diagnose word; the resolve made by the early compile's worker while the load ran; the driver's statistics on in 25 flights; the driver's disk cache as the machine had it. **The resolve was cold** (`from_cache=false`) in the 23 rungs that changed the word. In each of those it was the only cold creation of its process. 53 creations from the engine's cache were made beside it in 17 rungs, and none in the other 6 (the floor and five one-term rungs). The four flights of word 0 found it in the engine's cache (0.06 to 0.25 s). | **an upper bound**: a staging load beside it |
| R373's ten `A` flights (2026-12-11, 04:00 to 04:49) | `state.txt`, each flight's summary (the creations with the driver's statistics) | the village and `wind-street`, 640 × 360; one batch thread; the engine's cache off and the driver's disk cache in an empty directory of the run's own; statistics on; the class pipelines made one after another with none beside them; 33.7 to 35.6 GB free, the CPU at 5 to 24 % | **a cost** |
| R373's three `T` flights | the same | the village, all cold, the batch at its default width, statistics off; 50 cold creations beside the one-draw resolve in `T-v-one` | a cost with others compiling beside it: the control |
| The staging loads `A` and `S-on-0` of 2026-12-01 | `err.log`, `command.txt` | the forest staging loading at 4K; the module of that day, 7,072,488 bytes; statistics off; the engine's cache missed | an upper bound |

Only costs are fitted below. The ladder is set beside the fit and never mixed into it.

**The creations.** The ladder's cold rungs, every one from the same 6,782,888 bytes of SPIR-V. B is the fragment stage's driver binary, as the driver reports it. The fit is the next subsection's.

| Rung (word) | B, MB | Registers | Seconds logged | Beside it (cached) | The fit |
|---|---:|---:|---:|---:|---:|
| C0-floor (123111) | 0.142 | 89 | 36.9 | 0 | 21.5 |
| A-hits (123107) | 0.142 | 89 | 39.9 | 0 | 21.5 |
| A-sky (57575) | 0.155 | 96 | 42.1 | 53 | 21.7 |
| A-foliage (106727) | 0.155 | 96 | 42.6 | 0 | 21.7 |
| A-sun (123110) | 0.168 | 96 | 39.6 | 0 | 21.8 |
| A-bounce (90343) | 0.215 | 96 | 37.7 | 0 | 22.4 |
| A-tex (123079) | 0.231 | 128 | 39.2 | 0 | 22.7 |
| C2-ground (114887) | 0.751 | 168 | 48.2 | 53 | 32.5 |
| C3 to C8 (49351 to 132) | 0.766 to 0.892 | 168 | 50.6 to 54.6 | 53 | 32.9 to 35.9 |
| C9-nowat (128) | 0.892 | 168 | 51.3 | 53 | 35.9 |
| A-water (122983) | 4.376 | 168 | 187.0 | 53 | 164.5 |
| A-watray (122979) | 4.707 | 168 | 207.5 | 53 | 180.0 |
| S-tex, S-sun, S-ground, S-hits (32, 1, 8192, 4) | 5.338 to 5.553 | 168 | 261.5 to 284.2 | 53 | 210.7 to 221.5 |
| S-bounce, S-sky (32768, 65536) | 5.906, 5.912 | 168 | 310.8, 319.1 | 53 | 239.7, 240.0 |

R373's costs. Each value is the median of the runs. The class pipelines of a form are named by their binary, because the summary does not name the class.

| Module handed to the driver | SPIR-V, MB | B, MB | Seconds (runs) |
|---|---:|---:|---|
| `rt_terrain_stochastic` (the village), the one draw | 1.298 | 0.891 | 18.55 (18.3 to 19.9, six) |
| the same, the ground by the constant | 1.298 | 0.830 | 17.49 (16.9 to 18.2, three) |
| the same, the three mesh classes | 1.298 | 0.321 to 0.330 | 4.87 to 5.07 (4.7 to 5.6, six each) |
| the same, the sky by the constant | 1.298 | 0.064 | 2.34 (three) |
| its ground module | 1.277 | 0.830 | 17.01 (16.9 to 18.0, three) |
| its sky module | 0.107 | (the sky's) | 0.49 (three) |
| `rt_water` (`wind-street`), the one draw | 4.632 | 2.921 | 91.3 (88.3 to 95.6, four) |
| the same, its six surface classes | 4.632 | 1.081 to 1.247 | 32.4 to 34.5 (30.4 to 37.9) |
| the same, the sky by the constant | 4.632 | 0.516 | 18.56 (two) |
| its ground module | 3.946 | 1.125 | 30.2 (two) |
| its sky module | 0.784 | 0.517 | 7.56 (two) |

### Seconds against bytes

**The fit.** Over R373's eighteen contained points (a grid over both exponents, the two weights by least squares on relative error):

t ≈ 1.15 · S^1.5 + 18.3 · B^1.4 seconds,

where S is the SPIR-V handed to the driver and B is the fragment binary it made, both in MB. The relative error is 7.4 % rms, and no point is off by more than about 11 %. The exponents trade against each other: B at 1.3 to 1.5 (with S at 1.65 to 1.3) stays within 1.3 points of the best. B at 1.0 is three times worse (24 % rms), and so is B at 2.0 (21 %). **Both terms are superlinear.** The first is the driver digesting the module whatever it keeps: it is why the floor still cost 37 s in the ladder, and why a sky's pipeline drops from 18.6 s to 7.6 s on `wind-street` when the module shrinks and the program does not. The second is compiling what is left. R290's runaway grew about as the square of its module, but that was straight-line code, one copy repeated. The resolve's programs grow at about the power 1.4 of their binary.

**Size, not particular terms.** The village and `wind-street` points lie on one surface whichever class or variant made them, within the fit's error. In the ladder the seconds rise with B and nothing else: the floor and every one-term rung (B 0.14 to 0.23 MB) read 37 to 43 s, with no term apart from the others, and A-hits reads 3 s over the floor with the same program. The land's cumulative rungs (0.75 to 0.89 MB) read 48 to 55 s; the water and the near-wholes, 187 to 319 s, in the order of their binaries within about 12 s. A term costs what it adds to the program, at the power 1.4.

**The ladder against the fit** reads 1.14 to 1.97 times over it. The excess is about 15 s at every small rung and 22 to 79 s at the large ones. Two things could be that 15 s: the staging load running beside the compile, or the digestion of a 6.8 MB module growing faster than the fit, whose largest module is 4.6 MB. The logs cannot separate them. Nothing the design proposes hands the driver a module that size.

**Statistics are not why the ladder's large rungs are long.** The two loads of 2026-12-01, statistics off, created the forest's whole resolve cold in **352.1 and 333.6 s**. On the village, `T-v-one` (statistics off, 50 cold creations beside it) took 18.9 s against 18.3 to 19.9 alone with statistics on. The "about 95 s without statistics" in this page's conditions and on [the grounding page](pipeline-compile-grounding.md) comes from no run folder read here; the two that exist say five and a half minutes. The night's flight below has a pair that settles it.

### Which terms carry the seconds

A term's binary on the bare floor (its rung less the floor, or for the ground, less textures) against the binary the whole loses with it (the whole, 5.944 MB, less its `S` rung). Seconds by the fit's B term: the first column what the term adds to the floor's compile, the second what it carries of the whole's.

| Term (bit) | On the floor | Out of the whole | Ratio | Seconds on the floor | Seconds in the whole |
|---|---:|---:|---:|---:|---:|
| the water tier (128) | 4.234 MB | 5.052 MB | 1.2 | 143 | 206 |
| textures (32) | 0.089 | 0.606 | 6.8 | 1.2 | 31 |
| the sun's ray (1) | 0.026 | 0.547 | 21 | 0.3 | 28 |
| the layered ground (8192) | 0.520 | 0.518 | 1.0 | 9.9 | 27 |
| every ray (4) | 0 (no water to reach) | 0.392 | | 0 | 20 |
| the bounce's read (32768) | 0.073 | 0.039 | 0.5 | 0.9 | 2 |
| the sky's terms (65536) | 0.013 | 0.033 | 2.4 | 0.2 | 2 |
| foliage (16384) | 0.013 | not flown | | 0.2 | |

- **The water tier carries the compile**: 85 % of the whole's binary, and about 206 s of the 221 s the fit's program term gives the whole. Alone on a floor with no ray and no texture it is still 4.4 MB of binary: 187 s logged and about 165 s by the fit (145 of it the program's). That is the tier's own code, not its rays.
- **Water multiplies what it contains.** The sun's ray adds 0.026 MB to the floor and takes 0.547 MB out of the whole, 21 times as much; textures take 6.8 times their floor's share. The tier shades the land's terms again at its own places (R205's copies). The layered ground does not multiply: the same 0.52 MB on the floor and in the whole.
- **The land's own terms are small but for the ground.** Everything on the land but the ground (C8 less the ground's share) is about 0.37 MB. The layered ground adds 0.52 MB to that, and takes the registers to the cap.

### What a 5 s pipeline holds, and the variants that would get there

By the fit, a module of its own (SPIR-V about 1.46 times its binary, the village's ratio) compiles in 5 s at **about 0.37 MB of fragment binary, from about 0.54 MB of SPIR-V**. Folded at the driver from the village's 1.3 MB module the line is about 0.29 MB. From `wind-street`'s 4.6 MB module nothing passes: the digestion alone is 11.5 s. A specialization constant can stay a switch only inside a module of about 1.5 MB or less.

| Variant (what its facts fold out) | B, MB | Seconds, own module | Measured | How sure |
|---|---:|---:|---|---|
| the sky, no water tier | 0.064 | 0.4 | 0.49 (village module) | measured |
| the sky of a scene with water, the wet ground's and the open sea's gates folded out (R296) | about 0.06 | about 0.5 | 7.1 to 8.0 with the gates | high: it is the program above |
| a land surface with no layered ground and no water: the village's rigid, masked and deformed classes | 0.32 to 0.33 | 4.0 to 4.2 | 4.7 to 5.3 through the 1.3 MB module | medium: under the line by about a second, within the fit's error of it |
| the same on the forest (foliage, the bounce, the sun, the lights loop) | about 0.37 (C8 less the ground) | about 5.0 | not flown | low: on the line, and the ladder's rungs are upper bounds |
| the layered ground's class | 0.75 to 0.83 | 13.5 to 15.6 | 17.0 (village module) | measured: over by 3.4 times |
| the water tier alone, no ray, no texture | 4.38 | about 160 | 187 (ladder, upper bound) | high that it is far over |
| the water with its reflected hit shaded in a pass of its own (R380) | predicted 2026-12-11: the tier less at most the rays' 0.39; flown 2026-12-13: the whole less 0.85 to 0.95 | predicted over 100 | 65 to 75 s left (2026-12-13, `wind-street`, batch 91's gated binary, 640 × 360, one thread, both caches off) | measured: it stays over |

**What a variant has to be split by.** The sky and the land surfaces reach 5 s by facts a scene declares: no water tier (or its gates folded out where a class cannot meet water) and no layered ground. The layered ground does not. It is one fact, and its own 0.52 MB on a base of 0.27 to 0.33 MB would have to fall to under about 0.1 MB a piece. So the ground leaves the pixel's program (a pass of its own whose output the land's module reads), or splits along five or more of its own parts. The ladder holds the ground as one bit, so neither split is sized here: roadmap R384. The water tier is twelve times the line with no ray and no texture in it. No declared fact divides it. R380's reflected hit in a pass was predicted on 2026-12-11 to return at most the rays' 0.39 MB of the tier's 5 MB; flown on 2026-12-13 (`wind-street`, batch 91's gated binary, 640 × 360, one thread, both caches off) it returns 0.85 to 0.95 MB and 35 to 44 s, and leaves the whole at 65 to 75 s, still far over. The tier divides first by R319's three parts (the water's own pixels, the wet ground, the open sea's test), which the ladder added at 21:35 and never flew, and then by what the largest part holds.

### What the data cannot say, and the night's flight that would

The logs cannot say how the water tier's 4.2 MB divides among its parts, what the land surfaces cost as a fold on the forest's own terms, or whether the statistics lengthen a creation. The flight that would says all three at once. It is a chain of contained creations, one engine-view process each, on batch 91's gated release binary (copied out by the gate), in the conditions of R373's `A`: 640 × 360; the engine's cache off; the driver's disk cache in an empty directory of the run's own; one batch thread; statistics on; the one draw (`renderer.resolve.classes=off`) folded by a diagnose word.

- **On the village**, each of these alone on the floor: the floor, the sky, the sun, the bounce, textures, and textures with the ground; then everything but the ground; then the whole, with statistics and without.
- **On `wind-street`**: the floor; everything but water; R319's three parts each alone on the floor; the tier alone, and with its rays; R325's reflection not traced, and its hit a constant; then the whole, with statistics and without.

The order is smallest program first. Each creation runs under a timeout of three times its prediction (abandoned, never killed, and the chain stopped). Each flight's prediction is scaled by what the ones before it measured. A scene's first flight fills the chain's own derived-data root and is not a point. About 20 to 30 minutes on the card (the two first loads build their content) in about 75 minutes of wall, with two minutes between flights.

What each outcome would mean:

- The village's one-term rungs at 2 to 4 s and everything but the ground at or under about 6 s (folded) puts a land module under 5 s. R379 builds those. Over 7 s, the forest's land needs its lights split too.
- The ground's rung at 14 to 17 s holds the ground's 10 s. R384 sizes its parts.
- R319's three parts' binaries say which part of the water to divide. If the wet ground alone is over about 0.3 MB, the wet class cannot meet 5 s either.
- R325's two rungs against the whole say what R380's pass returns. The prediction is under a tenth of the 91 s.
- The two pairs without statistics settle the 95 s. Within a tenth, the ladder's seconds stand as read here. Three times quicker, every creation read with statistics on is that much long, this section's fit included.
- Each point's measured seconds against the fit with its measured binary: within 15 %, the fit stands; otherwise it is fitted again with the new points.

### The village half, flown 2026-12-12

The chain above flew on Saturday 2026-12-12 from 05:53:17 to 06:18:43, on batch 91's gated binary (`155a1718c`; the tree's root at `5290759e5`, whose later commits are a ceilings fold and a test-cost table). It flew the village and stopped at `wind-street`'s first flight (below). Every creation was cold, with 14 to 44 cold creations beside each one but the warm-up's. The machine: 27.0 to 27.4 GB free physical; others' CPU at each start 1 to 15 % (V-bounce's 43 %), its sampled median during each flight 5 to 13 %; the card's use median 0 %; no flight recorded the machine as loaded. B is the fragment binary the driver reports, in bytes; every village module handed to the driver was 1,298,208 bytes of SPIR-V. "Expected" is the chain's own prediction; "the fit" is the refit below.

| Flight (word) | B, bytes | Registers | Seconds | Beside it (cold) | Expected | Ratio | The fit |
|---|---:|---:|---:|---:|---:|---:|---:|
| V-ddc, the warm-up, no point (123111) | 141440 | 89 | 2.89 | 0 | 2.4 | 1.19 | |
| V-floor (123111) | 141440 | 89 | 3.06 | 14 | 2.4 | 1.26 | 2.86 |
| V-sky (57575) | 155008 | 96 | 3.09 | 16 | 2.5 | 1.22 | 3.02 |
| V-sun (123110) | 167296 | 96 | 3.30 | 17 | 2.5 | 1.30 | 3.18 |
| V-bounce (90343) | 213760 | 96 | 3.63 | 19 | 3.2 | 1.12 | 3.79 |
| V-tex (123079) | 230144 | 128 | 3.64 | 19 | 3.5 | 1.04 | 4.01 |
| V-noground (8192) | 378752 | 128 | 5.68 | 37 | 5.6 | 1.02 | 6.36 |
| V-ground (114887) | 749696 | 168 | 14.41 | 37 | 13.9 | 1.04 | 13.86 |
| V-whole (0) | 891136 | 168 | 18.45 | 44 | 17.2 | 1.07 | 17.19 |
| V-whole-ns, statistics off (0) | (not reported) | | 18.31 | 44 | 17.2 | 1.06 | |

- **The fit stands.** Fitted again with the eight statistics-on village points added to R373's eighteen: t = 1.139 · S^1.50 + 18.22 · B^1.40 seconds, rms relative error 7.3 %, against this page's 1.15 / 18.3 and 7.4 %. Every new point is within 15 % of it; the largest miss is V-noground, 5.68 s measured against 6.36 s.
- **The statistics change nothing** on the village: the whole read 18.45 s with them and 18.31 s without. `wind-street`'s pair is in the next section.
- **Against the outcomes above:** the one-term rungs read 3.06 to 3.64 s, everything but the ground 5.68 s, and the ground's rung 14.41 s.
- **Why `wind-street` was not flown.** Its warm-up (W-ddc: B 141952 bytes, 89 registers, 13.66 s against 12.2 expected, 37 cold beside it) created two cold water pipelines where R373's `A-w-c1` made one: `rt_water_stochastic` (5,023,456 bytes of SPIR-V, 13658 ms) and `rt_water` (4,632,152 bytes, 10807 ms). The chain's guard on the variant ended it there, as written, rather than measure a different program. So the eleven `wind-street` flights (W-floor to W-whole-ns) are owed, and before they fly, which of the two water variants is the scene's one draw has to be decided.

### `wind-street`, flown 2026-12-13

The eleven flights flew on Sunday 2026-12-13 from 07:18:44 to 07:52:34, after the warm-up W-ddc, on batch 91's gated binary run in place, in the conditions above (640 × 360, one batch thread, the engine's cache off, the driver's disk cache in an empty directory a rung, statistics on, the classes off, the owner's settings, 15 h). The variant guard was made a recorded fact instead of a stop: **every rung created both water modules cold**, one after the other on the one thread, so both are points. The log says which is the scene's draw: `early pipeline not taken asked=visibility_resolve_rt_water started=visibility_resolve_rt_water_stochastic`. The early compile chose the stochastic module from the scene's mesh files and the load asked for the plain one, so the plain module is the one draw and the stochastic one is compiled and never drawn (R377's flights on batch 92's binary log the same). 44 to 51 creations were cold beside each rung's resolves (44 on W-floor, 45 on W-sea, 51 on the rest). The machine: 20.8 to 21.7 GB free physical; others' CPU at each start 11 to 23 %, W-nowat's 40 % and W-whole-ns's 41 %; no flight was quiet, so each second is an upper bound. SPIR-V: 5,023,456 bytes for `rt_water_stochastic` and 4,632,152 for `rt_water`. B is the fragment binary, in bytes; "the refit" is the fit below.

| Flight (word) | stochastic: B | registers | seconds | the refit | plain: B | registers | seconds | the refit |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| W-floor (123111) | 141952 | 89 | 16.26 | 15.39 | 140288 | 89 | 13.13 | 13.64 |
| W-nowat, everything but water (128) | 408960 | 128 | 20.98 | 19.43 | 389504 | 128 | 18.17 | 17.36 |
| W-sea, the open sea's test (516199) | 141952 | 89 | 16.63 | 15.39 | 140288 | 89 | 12.78 | 13.64 |
| W-wet, the wet ground (778343) | 464896 | 168 | 21.31 | 20.46 | 443520 | 168 | 16.56 | 18.33 |
| W-wpix, the water's own pixels (909415) | 890112 | 168 | 30.97 | 29.74 | 871168 | 168 | 28.15 | 27.55 |
| W-water, the tier alone (122983) | 2007168 | 168 | 59.10 | 62.71 | 1920768 | 168 | 54.10 | 58.09 |
| W-watray, the tier with its rays (122979) | 2306944 | 168 | 72.07 | 73.15 | 2185600 | 168 | 66.74 | 67.13 |
| W-noreflect, R325's reflection not traced (1048576) | 2110720 | 168 | 65.43 | 66.25 | 2038656 | 168 | 62.86 | 62.05 |
| W-rshade, its hit a constant (2097152) | 2209152 | 168 | 74.42 | 69.68 | 2138112 | 168 | 69.63 | 65.47 |
| W-whole (0) | 3057408 | 168 | 109.56 | 101.65 | 2920576 | 168 | 102.18 | 94.49 |
| W-whole-ns, statistics off (0) | (not reported) | | 107.74 | | (not reported) | | 100.35 | |

- **The fit is fitted again.** Against the page's fit (1.139 / 18.22 at 1.5 and 1.4) three points miss by more than 15 %, all on the stochastic module's small programs: W-sea 1.19 times it, W-floor and W-nowat 1.16. With the twenty statistics-on points added to the twenty-six: **t = 1.073 · S^1.60 + 18.29 · B^1.40 seconds**, rms relative error 6.9 %. The B exponent is unchanged and the digestion term is a little steeper. Every `wind-street` point is within 10 % of it (0.90 to 1.08). The largest misses are still the village's sky, 1.17 and 1.16 times. A 4.6 to 5.0 MB module is now digested in 12.5 to 14.2 s by the fit, whatever its program keeps. The 5 s line of a module of its own stays at about 0.37 MB of binary.
- **The statistics change nothing** here either: the whole read 109.56 and 102.18 s with them, 107.74 and 100.35 s without, under 2 % apart. The ladder's seconds stand as read.
- **R319's three parts, each alone on the floor.** The open sea's test adds nothing to the floor's binary. The wet ground adds 0.32 MB (0.30 to the plain module), so its rung is 0.44 to 0.46 MB, over the 0.3 MB line: the wet class cannot meet 5 s as one piece. The water's own pixels add 0.73 to 0.75 MB. Together the three are 1.1 MB of the tier's 1.8 to 1.9 MB on the floor (W-water less W-floor). The rest is what the tier adds to the land's terms again.
- **R325's two rungs against the whole return far more than predicted.** With the reflection not traced, the whole is 0.95 MB and 44 s smaller (2.11 against 3.06 MB, 65.4 against 109.6 s). With its hit a constant, 0.85 MB and 35 s smaller. They are four tenths and a third of the whole's seconds. The prediction above was under a tenth of 91 s. So R380's pass for the reflected hit returns about 35 to 44 s of this scene's compile, and the whole without it is still 65 to 75 s.
- **The variant.** Both modules compile in proportion to their own bytes. The plain one is 2.6 to 7.4 s quicker a rung, the most on the whole. The stochastic module is created cold beside it on every load of this scene and drawn on none of them (the log line above): 100 to 110 s of a cold start that nothing draws (roadmap R396). The guess that chose it was the pack's: the scene's oaks are generated, and a generated mesh was read as reaching every stochastic role of the pack, here the generated rock and plaster sets'. Since R396 (2026-12-16) a flora file reaches only `<species>/<part>` roles, so the early compile starts the plain module; the cold load without that compile is measured after the merge.

### The layered ground by its parts

Roadmap R384, written on 2026-12-16; built on MSVC on 2026-12-18 (batch 99) at its first build, its two source cases and the device parts that hold the ground and the resolve's word green; not yet flown, and its fail-once is owed. The ladder holds the layered ground as one bit: 0.52 MB of fragment binary on a base of 0.27 to 0.33 MB, and 17.0 s as its own module. To reach 5 s it has to leave the pixel's program or split into pieces of about 0.1 MB each. This section adds the instrument that divides it, sizes the two splits from figures already measured, and gives the rule that will choose between them once the flight has run. The land's terms flown on 2026-12-15 (above) add one more fact. **With the water out, the layered ground is what overflows the instruction caches**: the misses fall from 16 % to 3 % without it. It is also the term that costs about 0.4 ms for sharing a program with the bounce's read.

**The instrument.** It uses bit 30 of the resolve's diagnose word (`gfx::k_resolve_diagnose_ground_parts`) with a code in bits 17 to 19 that says which part (`gfx::resolve_diagnose_ground_word`). It is a measurement like R316's: it gives a wrong picture by design and is set by `renderer.resolve.diagnose`, which now takes 0 to 2147483647. It is one bit and a field rather than four bits because bits 26 to 29 are R329's and R330's and bit 31 is G250's. The field is the water's three measurement bits (the water's own pixels, the wet ground, the open sea's test). Every test of those bits in the resolve stands under `RESOLVE_WATER`, and the parts module refuses that define, so in the one module that reads the code they have no other meaning. `static_assert`s in `visibility_resolve.h` and the source case hold both facts. The word is read only by a measurement module, `visibility_resolve_rt_terrain_stochastic_parts`. That module is the traced layered-ground variant with stochastic mesh materials (the village's draw, and the forest's module without its water) with `TERRAIN_PARTS_OUT` defined as the word. It is in the tests' shader set and embedded in no engine binary. A flight puts its SPIR-V in the variant's place with a `--shaders` manifest, R297's way (the resolve in passes, "To read a rung again"). Every module the engine draws is compiled without the define, so its text is what it was. The roadmap row named the ground's blend, detail and projection; the lattice's tiles are the fourth part because they are the stochastic layer's own unrolled loop.

| Code (word) | What is folded out, in `terrain_material.slang` | Already read in scratch |
|---|---|---|
| 1, blend (1073872896) | the mask's slots but the first, the height blend, and W68's layers past the first (`sample_terrain_material`) | R297's rx3, two layers a pixel: 0.19 MB of the forest's 0.89 MB module without water; rx2, the height blend never taken: 0.009 MB |
| 2, detail (1074003968) | every map read of a layer, which leaves each layer at its means (`terrain_layer_sample`) | none |
| 3, projection (1074135040) | a layer's side planes, leaving the top plane alone at the whole share (`terrain_layer_sample`'s stochastic and tiled loops, and the blend's axes) | none |
| 4, tiles (1074266112) | a stochastic layer's lattice tiles but the first (`terrain_hex_sample`) | none |

Codes 5 and 6 are the two unions below. **Code 7 (1074659328) takes nothing out**: it is R224's count of what a pixel's read of the bounce's cache does, written as the pixel's codes ([a pixel's read counted](gi-cache-read.md#r224-a-pixels-read-counted)). The field is full with it.

The row's "detail" has two readings, and the bit takes one of them: the layers' own map reads. The other reading is W42's ground detail, the ripples drawn after the ground's call. It sits outside the ground's bit already, and R297's rung rw65536 read it at 56 KB, so it gets no bit here. Two other parts are left unfolded. The first is R99's responses and the formation bands (`terrain_respond`, `terrain_formation_band`); they get a fifth bit if the four parts leave more than 0.1 MB unexplained. The second is the ground met at a ray's hit (`terrain_hit_material`): R305's hitX read it at 0.38 MB of the forest's draw. That one is the bounce's and the reflection's read and not the pixel's, and neither split below takes it out.

**The parts are nested, not separate pieces.** The detail fold returns before a layer's stochastic and tiled loops, so it also takes out everything the projection and tiles folds take out inside a layer. The projection fold drops two planes, and with them those planes' lattice tiles. The blend fold drops three slots, each with all three of the others inside it. The shares are therefore not added. The pieces are read as differences (below), and one rung more, P-projtiles (code 5, projection and tiles together, 1074397184), gives the union the subtraction needs.

**The flight.** It runs in R382's conditions on the village: 640 × 360, one batch thread, the engine's cache off, the driver's disk cache in an empty directory for each rung, statistics on, the classes off, and the owner's settings. The binary is the branch's own `msvc-release` engine-view, because the word passes the new bits only from this change. Each rung is one process under its own GPU lock.

**The gate comes first and stops everything after it.** It is three flights:

- **P-probe**: the floor's word (123111) on the parts module. It fills the chain's derived-data root, and it stops red if the logged resolve's SPIR-V is not the parts module's, because that means the swap did not take.
- **P-variant**: word 0 with no swap. This is the drawn module, R382's V-whole again on this binary.
- **P-zero**: the parts module at word 0. A specialization of 0 folds every part's test away, so its B should be P-variant's.

**A difference of up to 1 % of B is allowed** (about 9 KB of the village's 891 KB). Over that, the gate stops with the two figures, and none of the remaining rungs fly. The 1 % is there because P-zero's SPIR-V is not the variant's bytes: it keeps the unfolded tests, which the driver should remove. A residue of a few kilobytes would move a predicted second by 1.4 % (B enters at the power 1.4). That is a fifth of the fit's 6.9 % spread, so it is below anything the seconds can resolve. It is also under the smallest share this section reads (R297's height blend: 9 KB stands at the edge, and every other piece is ten times that). The shares are read against P-zero, and the difference is printed beside them.

**Then the parts**, smallest program first:

- **P-noground**: 8192, the base with the whole ground out (R382's V-noground: 378,752 B).
- **P-parts**: code 6, the four together (1074528256).
- **P-detail**, **P-projtiles**, **P-blend**, **P-projection** and **P-tiles**.

The reducer reads every share against P-zero (P-zero's B less the rung's) and reports these pieces:

| Piece | Read as | What a split would hold |
|---|---|---|
| the ground at one slot | P-blend's B less P-noground's | the program one layer of the mask costs, with every part in it |
| the slots past the first | P-blend's share | three copies of the above, and the height blend |
| the tiles past the first | P-tiles' share | in all four slots |
| the side planes, less their tiles | P-projtiles' share less P-tiles' | in all four slots |
| the maps' own reads | P-detail's share less P-projtiles' | in all four slots |
| what the four leave | P-parts' B less P-noground's | |

Each rung's seconds are read against the fit with its own S and B. **A rung whose B equals P-zero's is red**: its fold did not take. The program is the module's, and its specialization depends on no scene data, so every part's code is in it whatever the village's layers are.

**The two splits, sized from what is measured.** Seconds are by the page's fit, t = 1.073 · S^1.60 + 18.29 · B^1.40 (MB), quoted with its rms error of ±6.9 % (its stochastic points ran 1.16 to 1.19 times the fit before this one). The S of a module of its own is 1.46 times its B, as on the village, unless it was measured.

| Split | The module | B, MB | Seconds by the fit (±6.9 %) | What the frame risks |
|---|---|---:|---:|---|
| **A, the ground's material in a pass of its own**: the pass | R305's passB: the decode, the reconstruction and `sample_terrain_material` in a compute entry (S 0.225 MB, measured) | 0.49 | 6.8 (6.4 to 7.3) | a buffer of 48 B a pixel (398 MB at 3840 × 2160; 133 MB packed to 16 B, which R305 called a shortcut), written and read once a frame. That is about 0.8 GB of traffic at 4K: 0.8 ms for each TB/s the card sustains on it, or about 0.45 ms at the 1.8 TB/s R305 used, which is an inference and not a measurement. Plus a second decode and reconstruction. |
| A: the village's land as one program, reading it | V-noground's 378,752 B plus the read's 0.03 (R305: cutA at w128, 409,600 B, less w8320, 379,648 B) | about 0.41 | 5.7 (5.3 to 6.1) | what A returns: the ground's 0.49 to 0.60 ms of the stand-in's 3.0 ms resolve (R305, folded) moves to the pass, and the 0.4 ms of sharing with the bounce's read is what a division can return (above) |
| A: the village's land with its classes split, reading it | R373's three mesh classes without the ground (0.32 to 0.33, each a module of its own) plus the read's 0.03 | about 0.36 a class | 4.8 (4.4 to 5.1) a class | as above, plus the classify pass and a draw per class |
| A: the forest's land without water reading it | cutA at w128, measured | 0.41 | 5.7 (5.3 to 6.1) | as above |
| **B, the ground split by its parts** | not known until the parts fly; each piece would need about 0.1 MB or less over the land's base | at most 0.37 a piece | 5.0 (4.6 to 5.3) a piece at the line | the classify pass and a draw per class (R406's zones are not read yet), and per-pixel facts no scene declares (a pixel's layer count, which projections it keeps), so a classification has to compute them every frame; the 0.4 ms of sharing is not returned unless the bounce's read leaves too |

- **Provisional choice: A, the pass.** It rests on three points.
  - B's pieces are not facts a scene declares, so B has to classify pixels by their ground every frame, and the module count grows with every piece.
  - A's land side is over the line as one program: 5.7 s on both scenes, 5.3 to 6.1 with the spread. It is within the fit's error of the line (4.4 to 5.1) only with the village's classes split, which the flight runs off. So A alone does not bring the land under 5 s; it needs the classes split as well, or the land's next term out (the sun's rays or the bounce's read, above).
  - A's own pass is 6.8 s (6.4 to 7.3), over by 1.4 to 2.3 s, and that is what the flight can settle. If **the slots past the first are 0.12 MB or more**, a pass that loops over the mask's four slots at run time instead of unrolling them keeps about one slot's program and comes in under the line. Then A stands. If not, the pass splits again by the largest piece the table names.
- **B instead** if a split by parts can hold every piece under the line. That needs the ground at one slot to be 0.1 MB or less, so that a program a layer is under the line. Or, with the ground at one slot over that, it needs each in-slot piece at one slot (the tiles, the side planes and the maps' reads, each divided by the four slots) and what the four leave to be 0.1 MB or less. Either way, the parts could then each be a class's fact without a pass's traffic.
- **The frame cost A risks** is the buffer's traffic against what it returns. By arithmetic, the traffic at 4K is 0.8 ms at 1 TB/s and about 0.45 ms at the 1.8 TB/s R305 inferred. It returns up to the 0.4 ms of sharing, and moves the ground's own 0.5 to 0.6 ms to a pass that runs with a cooler instruction cache. Neither figure has been flown as a pass. A's gain is the compile: one 17 s program becomes a pass of about 7 s and a land of about 6 (5 to 5.1 with its classes split), created in parallel.
