# What a thread's live state costs, measured in a bottle (R286, 2026-11-30)

**In five lines.** The forest's resolve takes 168 registers a thread, so an SM of the RTX 5090 holds twelve of its 48 warps ([frame waits](frame-waits-on-the-card.md#why-the-resolve-holds-a-fifth-of-the-slots)), and R283 is about to cut it into passes on that arithmetic. This page holds the work equal and moves only the live state: three kinds of work a frame is made of, each in a form whose thread keeps few values alive across its costly step and a form that keeps many, the same instructions in both, on the engine's own device. **Going from twelve warps an SM to forty-eight (forty for the rays) bought 5 % on arithmetic (inside the ±10 % its compiled schedule moves by, the sweep below), 2 % on dependent reads through memory and nothing measurable on ray queries** (passes in sequence, two flights each); **going from twelve down to eight cost 31 %, nothing and 53 %**. At twelve warps the arithmetic issued on 82 % of cycles, the ray load on 12 % and the reads on 1 %, each about what the same work issued at forty-eight: what a warp waits on decides its time, and twelve warps were enough to keep the arithmetic pipes and the RT units as busy as forty-eight kept them. **The card at a load that fills it reads 535 to 550 W** on `nvidia-smi`'s board power (limit 600 W, never reached), against the forest's 399 W; and a ray load issuing on 12 % of cycles draws as much as arithmetic issuing on 86 %, so high watts do not say the card is busy.

## The sources, and what each predicts

- **NVIDIA, *CUDA C++ Best Practices Guide*** (read 2026-11-30, docs.nvidia.com, §11.1 to §11.3). Occupancy is the ratio of active warps an SM to the most it can hold; registers are allocated per block and rounded up to 256 a warp, so "heavy register use reduces how many blocks fit"; executing other warps is what hides a stall; most arithmetic instructions have a latency of "typically 4 cycles" (on compute capability 7.0); "higher occupancy does not always equate to better performance", and with "a high degree of exposed instruction-level parallelism" latency can be covered at low occupancy, while low occupancy "always interferes with the ability to hide memory latency". **Predicts**: arithmetic with independent instructions loses little at low occupancy; memory latency needs warps.
- **V. Volkov, *Better Performance at Lower Occupancy*, GTC 2010** (the slides, read through a mirror of the talk, 2026-11-30). Little's law: the parallelism needed is latency times throughput, and it may come from threads or from independent instructions in a thread; on the GF100 an arithmetic pipe needed about 576 threads an SM with no instruction-level parallelism and about 192 with four independent instructions; memory needs bytes in flight, so a thread that fetches more needs fewer neighbours (8 `float4` a thread reached 84 % of peak at 4 % occupancy); faster codes at lower occupancy (CUFFT 2.3, CUBLAS 2.0, a matrix multiply at 33 %). **Predicts**: the arithmetic load here, four recurrences a thread, needs about a quarter of the warps a one-chain loop would; a dependent-read chain has one load in flight a thread, so its speed is warps times bytes in flight until the memory system is the limit; ray traversal is a latency the thread does not hide itself.
- **S. Laine, T. Karras, T. Aila, *Megakernels Considered Harmful: Wavefront Path Tracing on GPUs*, HPG 2013.** **The abstract was read; the full text was not** (the fetch tool could not extract the paper's PDF, and no copy was saved to read another way). The abstract names "high register usage that lessens the latency-hiding capability" and control-flow divergence as a megakernel's two penalties, and finds the wavefront formulation "much better suited for real-world use cases" with several complex materials. None of its figures is used here. **Predicts**: a kernel holding a large state across its memory waits and ray casts runs with too few warps to hide them; this page measures the register half of that claim alone, without divergence.

## How it was measured

- **The bench**: `domain/gfx/bench/occupancy_bench.cpp` and `shaders/occupancy_*.slang` ([bench](../subsystems/bench.md#the-occupancy-reference-loads-engine_gfx_bench) says how to run it). 2,097,152 threads in groups of 128 (eight full waves of 48 warps on 170 SMs), each running one step: **arithmetic**, 24,576 rounds of four independent FMA recurrences (instruction-level parallelism 4); **dependent reads**, 64 loads a thread, each address the last word read, through 2^28 words (1 GiB, about ten times the L2); **ray queries**, 96 incoherent rays a thread (an origin anywhere in the structure's box, a direction anywhere on the sphere, closest opaque hit) against a top-level structure of 49 instances of one 8,192-triangle tile with overlapping footprints, 401,408 triangles.
- **Few and many, the same work**: before the step each thread makes K values, each the next link of one hash chain; in the few form each value is folded into the step's seed as it is made, so none is alive across the step; in the many form the chain's last link seeds the step and all K are folded into its result after it, so all are alive across it, and the compiler cannot rebuild them after the step without running the chain twice. Both forms run K hash links, K fold links and the step. K was set per load from the driver's counts to put the many form at the resolve's size (76 values for the arithmetic, 88 for the reads, 60 for the rays), and 150 for a third form at the 255 a thread may hold.
- **The register count** is the driver's (`ENGINE_PIPELINE_STATISTICS=1`, [gfx](../subsystems/gfx.md#what-the-driver-says-a-pipeline-costs)), read in a smoke run of its own, since a statistics run is not a timing run. **Warps an SM** follow from it on this card (65,536 registers an SM, allocated 256 a warp, groups of four warps, at most 48), and the counters' own warps in flight say the same (below).
- **The flights**: batch 81's tree (`b81-R286`), `msvc-release`, the RTX 5090 (driver 621.24, power limit 600 W), each flight one run of all twelve variants under the GPU lock, `--min-time=1500` (each variant about 13 s of dispatches), `nvidia-smi dmon -s pucvmt -o DT -d 1` beside it cut into each variant's window by the bench's own first and last dispatch times, 1 s trimmed at each end. **M3** (22:07) runs each submit as four passes of the render graph with a barrier between them, so every dispatch runs to its tail as a frame's pass does and the card is not idle while the host waits; **M2** (21:59) the same four dispatches with no barrier between them, so neighbours overlap at their edges; **M1** (21:51) one dispatch a submit, the card idle while the host waits, with the reads at 512 steps and the rays at 16 (sizes changed after it). A figure is one dispatch's GPU time by `gfx::GpuTimer` (the zone's quarter in M2 and M3), the median of 440 to 860 dispatches.
- **The counters**: one Nsight Systems 2026.6.1 capture, metrics only (`--trace=none --gpu-metrics-devices=0 --gpu-metrics-frequency=1000`, the device's default set, unelevated), of the whole bench as M3 at `--min-time=500` (N1, 22:13 to 22:15, 66,131 instants). The bench's own output does not reach nsys's on this machine, so the twelve variants were found in the signal: they run in a known order and every neighbouring pair differs in compute warps in flight; the twelve runs of one level longer than a second came out in exactly the expected order and length (4.3 to 5.4 s), read with 0.2 s trimmed at each end. The capture and its export stay outside the repository with the batch's notes; the reduction is a scratch script outside it too.
- **The machine** (an upper bound on every figure): others' CPU at 97 to 100 % through every flight (two other coordinators' builds), 14 to 28 GB of physical memory free at the flights' ends (0.9 GB at M1's), the session unlocked; the card 1 to 2 % busy and 6.9 to 7.1 GB in use (the desktop) at every flight's two ends, and nobody else's flight on it under the lock. The loads are the card's alone: the host's load moves when a dispatch is submitted, not how long the card takes with it.

## The loads

| load | form | live values | registers (spill) | warps an SM | M3 ms | M2 ms | M1 ms | W (M3) |
|---|---|---:|---:|---:|---:|---:|---:|---:|
| arithmetic | few | 76 | 38 (0) | 48 | 4.389 | 4.342 | 4.014 | 535 |
| | many | 76 | 164 (0) | 12 | 4.609 | 4.569 | 4.456 | 522 |
| | few | 150 | 38 (0) | 48 | 4.411 | 4.335 | 3.981 | 537 |
| | most | 150 | 255 (0) | 8 | 6.022 | 5.936 | 5.770 | 460 |
| dependent reads | few | 88 | 38 (0) | 48 | 7.405 | 7.406 | 54.18 † | 294 |
| | many | 88 | 168 (16 B) | 12 | 7.565 | 7.543 | 59.14 † | 284 |
| | few | 150 | 38 (0) | 48 | 7.395 | 7.418 | 53.89 † | 295 |
| | most | 150 | 255 (16 B) | 8 | 7.567 | 7.595 | 59.52 † | 288 |
| ray queries | few | 60 | 48 (16 B) | 40 | 5.889 | 5.700 | 0.885 † | 524 |
| | many | 60 | 168 (16 B) | 12 | 5.911 | 5.799 | 0.970 † | 540 |
| | few | 150 | 48 (16 B) | 40 | 5.901 | 5.728 | 0.901 † | 535 |
| | most | 150 | 255 (160 B) | 8 | 9.023 | 8.928 | 1.666 † | 499 |

† M1's reads ran 512 steps and its rays 16, so those columns compare within themselves only. Milliseconds are medians; the 10th to 90th percentile is within ±3 % of the median in M2 and M3 (±5 % for M1's reads). Watts are the board power's median over the variant's window in M3 (M2 within 15 W of it; the range inside a window 5 to 20 W).

**What the counters read** (N1, the device's general set, every figure a share of its peak, the median then the 10th to 90th percentile; warps in flight is compute warps, 100 % being 48 an SM):

| load | form | warps in flight | SM issue | SMs active | DRAM read | GPC clock |
|---|---|---:|---:|---:|---:|---:|
| arithmetic | few | 100 (63–100) | 86 (60–86) | 100 | 1 | 2,823 MHz |
| | many (164) | 25 (18–25) | 82 (60–82) | 100 | 1 | 2,826 |
| | most (255) | 16 (12–16) | 68 (48–68) | 100 | 1 | 2,829 |
| dependent reads | few | 99 (71–99) | 1 (1–1) | 100 | 33 | 2,893 |
| | many (168) | 24 (19–24) | 1 (1–1) | 100 | 33 | 2,893 |
| | most (255) | 16 (13–16) | 1 (1–1) | 100 | 33 | 2,893 |
| ray queries | few | 83 (59–83) | 12 (9–12) | 100 | 1 | 2,824 |
| | many (168) | 25 (18–25) | 12 (9–12) | 100 | 1 | 2,825 |
| | most (255) | 16 (12–16) | 8 (6–8) | 100 | 1 | 2,861 |

The second few form of each load (150 values) read within a point of the first. The warps in flight are the register arithmetic exactly: 25 % is twelve warps, 16 % eight, 83 % forty (the ray load's few form holds 48 registers, which is ten groups of four warps).

## For each kind of work, twelve warps against forty-eight

| work | 48 → 12 warps (M3; M2; M1) | 12 → 8 warps (M3; M2; M1) | at 12 warps the SM issues | what the time is |
|---|---|---|---|---|
| arithmetic, ILP 4 | **1.050**; 1.052; 1.110 | **1.307**; 1.299; 1.295 | 82 % of cycles | the FMA pipes, and the issue rate when they starve |
| dependent reads through DRAM | **1.022**; 1.018; 1.092 | **1.000**; 1.007; 1.006 | 1 % | the memory system's rate for scattered 4-byte reads (a third of the DRAM's read peak), reached by every form |
| ray queries, incoherent | **1.004**; 1.017; 1.096 | **1.527**; 1.540; 1.718 | 12 % | the RT units' traversal rate, reached at twelve warps and not at eight |

(Ratios of one form's median to the other's in one flight; the rays' "48" is 40.)

- **Arithmetic**: Volkov's case. Four independent recurrences and three warps a scheduler cover the pipe's latency, so twelve warps lose 5 %; at eight warps (two a scheduler) the issue falls from 86 % to 68 % and the time rises by 30 %.
- **Dependent reads through memory**: the time does not move with the warps between eight and forty-eight. With one load in flight a thread, eight warps an SM keep about 43,000 scattered reads in flight across the card, already enough to hold the memory system at its rate for this pattern (a third of its read peak, 56 % of the memory controller's time in `dmon`); a load whose reads hit in the caches would need its warps for latency instead, and is not measured here (below).
- **Ray queries**: twelve warps keep the RT units as busy as forty do (5.91 against 5.89 ms, 12 % issue in both), and eight do not (9.02 ms, 8 %). The units, not the shader's issue, are the limit, and twelve warps of this work are on the right side of that limit by an unmeasured margin.
- **The single-dispatch flight (M1) reads every twelve-to-forty-eight ratio 6 to 9 points higher** than the passes in sequence (1.110, 1.092 and 1.096 against 1.050, 1.022 and 1.004), and its arithmetic's few form 9 % faster in absolute terms than the same form in M2 and M3 at the same clock and lower power (486 W against 535). A dispatch alone on an idle card, waited for by the host, is not a pass among passes; the difference is not explained here (a dispatch's ramp and tail are a few tens of microseconds, not 0.4 ms), and the pass-in-sequence figures are the ones a frame is read against.

## What it predicts for a pass that mixes them, and its limits

**A prediction, not a measurement.** For a pass whose time is made of these three kinds of work — arithmetic with some independent instructions, scattered reads that miss the caches, and incoherent ray queries — raising its warps from twelve to forty-eight should return a few percent (at most about 5 %, the arithmetic's share of it), and cutting them to eight should cost a third to a half of its arithmetic and traversal time. So **the forest resolve's cap of twelve warps is not by itself a reason to expect a large return from more warps**: its 15 % issue at 21 % of the slots ([frame waits](frame-waits-on-the-card.md#7-the-label-free-split-r219-stage-2-2026-11-30)) is the ray load's signature here (12 % issue at 25 %), and that load was as fast at twelve warps as at forty. What R283's legs are held against: a split pass that fills more slots and is not faster is this page's ray row; a split that is faster says the resolve's time is in work these loads do not have.

**The limits, each a way the resolve differs from a bottle:**
- **Cached latency is not here.** The resolve's texture reads, its light grid and its material table mostly hit the L1 and L2, where a read waits about a hundred cycles rather than queueing at DRAM; a dependent chain through a cached working set is latency-bound with few warps, and is the one kind where Volkov and the CUDA guide predict that warps matter most. It is the first load to add (R290).
- **No divergence.** Every thread of a load runs the same path; the resolve's pixels take different materials, lights and ray counts, which is the megakernel's other penalty (Laine et al.), not measured here.
- **Uniform work, and long.** Each dispatch is milliseconds of one kind of work; a frame's pass mixes them within a warp, and its edges (ramp, tail, barriers) are a larger share of a short pass.
- **One structure, one ray distribution.** Incoherent rays against 401,408 triangles in 49 overlapping instances; the forest's structures are millions of triangles and its shadow rays are coherent toward the sun, which changes the traversal's rate and possibly where the limit sits.
- **One card**: an RTX 5090 at 2.8 GHz with 170 SMs. A card with fewer RT units or less memory bandwidth reaches its limit with fewer warps; one with more needs more, so the ratios here are this card's.

## The arithmetic swept, and what the watts can and cannot say

**The sweep** (M4, 22:56, and its Nsight capture N2, 23:11; the coordinator's addition of the evening, from the owner's point that watts are a one-sided signal): the arithmetic's many form at three more amounts of live state, 12, 25 and 54 values, which the driver gave 36, 61 and 120 registers — 48, 32 and 16 warps an SM, by the counters (100, 67 and 33 % of the slots) — beside the four forms above, in one flight. The machine: others' CPU 65 to 85 %, 17 to 20 GB free, the card idle at both ends.

| form | registers | warps an SM | ms (M4) | SM issue (N2) |
|---|---:|---:|---:|---:|
| few (76) | 38 | 48 | 4.441 | 86 % |
| few (150) | 38 | 48 | 4.472 | 86 % |
| sweep, 12 values | 36 | 48 | 4.627 | 83 % |
| sweep, 25 values | 61 | 32 | **5.060** | 79 % |
| sweep, 54 values | 120 | 16 | **4.116** | **95 %** |
| many (76) | 164 | 12 | 4.716 | 82 % |
| most (150) | 255 | 8 | 6.151 | 68 % |

**The arithmetic's time is not a function of its warps between sixteen and forty-eight**: the fastest point holds sixteen warps (4.12 ms, 95 % issue) and the slowest of those five holds thirty-two (5.06 ms, 79 %). The step is the same source in every form, so what moves is the instruction schedule the compiler chose under each register budget, and it moves the time by more (±10 %) than the warps between twelve and forty-eight do (5 %). Read the arithmetic's twelve-against-forty-eight ratio above as "within what code generation moves"; the drop at eight warps (68 % issue, +31 %) is the one this load shows clearly.

**Watts beside the issue rate, every load of the evening, sorted by issue** (board power by `nvidia-smi dmon`, the median over the variant's window, M3 and M4 where both flew; the clock is `dmon`'s lowest in the window; issue and warps from N1 and N2; no window recorded a power or thermal violation, `pviol` and `tviol` 0 throughout):

| load, form | warps an SM | SM issue | W | clock MHz |
|---|---:|---:|---:|---:|
| reads, few / many / most | 48 / 12 / 8 | 1 % | 294 / 284 / 288 | 2,887 to 2,895 |
| rays, most | 8 | 8 % | 499 | 2,865 |
| rays, few / many | 40 / 12 | 12 % | 524 / 540 | 2,820 / 2,827 |
| arithmetic, most | 8 | 68 % | 460 / 457 | 2,827 |
| arithmetic, sweep at 32 warps | 32 | 79 % | 531 | 2,827 |
| arithmetic, many | 12 | 82 % | 522 / 508 | 2,827 |
| arithmetic, sweep at 48 warps | 48 | 83 % | 529 | 2,820 |
| arithmetic, few | 48 | 86 % | 535 / 532 | 2,827 |
| arithmetic, sweep at 16 warps | 16 | 95 % | 550 | **2,812** |

- **Low watts say the card is held back; high watts do not say it is busy.** The reads fill 99 % of the slots and issue on 1 % of cycles at about 290 W: a card that is waiting draws little, whatever its slots read. But **the ray load at 12 % issue draws 524 to 540 W, the same as the arithmetic at 79 to 86 %**: the RT units' work costs power the SM's issue rate does not count, so a pass bound by traversal and one bound by arithmetic cannot be told apart by watts.
- **Within the arithmetic, the watts rise with the issue rate and flatten**: 457 to 460 W at 68 %, 508 to 535 W between 79 and 86 % (where the same form read 14 W apart in two flights, so the points inside that band are not told apart), 550 W at 95 %. **The points do not settle where the power stops rising**: it had not stopped by 95 % issue, the most any load reached, and the board's 600 W limit was never met.
- **The clock moves a step with the power, not at a cap**: 2,887 to 2,895 MHz at 290 W, 2,820 to 2,827 between 460 and 540 W, and 2,812 at 550 W, the only window to go below 2,820, with no power violation reported. So at 550 W the card gives up a bin of its clock (0.5 %) before any limit; a load that drew more would be read against a slightly slower clock, which is the sense in which watts near the top stop separating loads.

## The card at a load that fills it

The yardstick a frame's passes are read against: **535 to 550 W** of board power (`nvidia-smi`, the median over a window of 12 to 14 s) for arithmetic or ray traversal that keeps every SM active and issuing — the arithmetic's few form 535 W in M3 at 86 % issue and 100 % of the slots, its second few form 537 to 544 W, the rays' few forms 524 to 546 W, the sweep's sixteen-warp point at 95 % issue 550 W — at 2,812 to 2,827 MHz, the board's limit 600 W. Against it: **the forest's standing frame drew 399 W** over §7's flight seconds without the sampler ([frame waits](frame-waits-on-the-card.md#f1-the-standing-pose-1520-the-base)), about 74 % of the yardstick; **a load whose slots are all full and all waiting draws about 290 W** (the reads: 99 % of the slots, 1 % issue), so watts follow issue and the units' activity, not slots in flight; and a load held to eight warps drew 460 to 500 W. **These are `nvidia-smi`'s figures, another instrument than the owner's meter on the card's cable** (which reads about 620 W at a full load and under 400 W in the forest): the two need not agree in level, and a ratio taken on one instrument is the comparable figure.

## What this does not cover

- The cached-read load and a mixed load with divergence (roadmap R290).
- Watts under Nsight: the capture was not used for any watt figure (sampling costs the card 53 to 78 W, §7 of [frame waits](frame-waits-on-the-card.md)); every watt here is from flights without it.
- Each figure is one or two flights of one machine on a busy evening (others' CPU near 100 %); M2 and M3 agree within 3 % on every load, which is the repeat this page rests on.
