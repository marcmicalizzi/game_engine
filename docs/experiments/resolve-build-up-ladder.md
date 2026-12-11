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

## What is not here yet

- **The capture between the ends**, everything but water (0.89 MB of driver binary, 3.40 ms): it says whether the land's shader alone is already past what the card fetches cheaply. The chain's own time limit ended before it flew.
- **Five rungs inside the water** (its pixels' terms one at a time, and the reflected hit's shading apart from its trace), which split the 5.9 ms.
- A capture is thirty seconds here and its read forty minutes; ten seconds and one read is the next one's shape.

## Reading these numbers on other hardware

One card, the development desktop's, which is near the top of what the engine will run on. The register cap and the instruction store are the card's; the fixed 37 s is this driver and this processor. The ordering of the findings should carry (a fold at the driver does not shorten a compile; a large shader asks more of the instruction path than a small one); the figures do not.
