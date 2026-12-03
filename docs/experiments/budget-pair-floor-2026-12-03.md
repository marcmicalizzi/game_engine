# The pair's floor: one binary against itself on a busy machine (T253, 2026-12-02 to 03)

A frame budget over its limit on a busy machine has been refused a verdict (exit 4), and the
remedy, a quiet machine, is one nobody can promise on a box shared by a dozen agents and the
owner's own sessions. Roadmap T253 judges such a flight by a **pair** instead: the previous gated
binary flown beside the tip in the order previous, tip, tip, previous, and each budgeted line the
tip is over its limit on compared side with side ([bench](../subsystems/bench.md#a-busy-flight-judged-by-a-pair)
has the rule). A pair says "no dearer than the previous binary" only within the difference two
flights of **one** binary show on the same machine in the same minutes: the floor. This page
measures it, before anything is judged by it, and says which statistics a pair can hold at all.

## What was flown

- **The binary**: batch 82's gated `msvc-release` `engine-view` (main's code at `0f277c29`, copied
  out by `tools/after-gate.ps1`; SHA-256 `818ec833ccd5fc89…`), copied once into the row's scratch.
  Both sides of every pair are that one file.
- **The runs**: every run of `content/budgets/frame-budgets.json` but `overlook-1080p` and `static-1080p-rt`, through the
  base tree's own `tools/frame-budget.ps1` (`-Run <id> -Exe <copy> -WaitQuiet 0`), so each flight
  is exactly a gate flight: the frame thread pinned (`-FrameCpu auto`, logical CPU 4), the GPU lock
  taken a flight, no material pack, the budget's own arguments, plus `--ddc <one scratch root>`
  for both sides (a copied-out binary finds no root and would decode its textures, which on the erg
  is 0.09 ms of resolve: [bench](../subsystems/bench.md), "a pairing that lied"). Both left-out
  runs draw the Khronos glTF samples (the overlook its models, the static world its lantern), which
  this worktree had not fetched, and the row downloaded nothing (the gate copies them in with
  `-SamplesFrom`); their floors are owed, and until they are measured their lines are held by the
  same floor as the rest (runs of 0.15 and 0.52 ms whose lines are hundredths of a millisecond, so
  the floor's absolute part governs them).
- **The order**: for each run in turn, A B B A (four flights of the same file), two minutes between
  flights as the night's rules ask of a hand flight; the gate's own pair flies its four back to back
  under one lock each, so the floor here, with its gaps, is the wider of the two.
- **The watts**: `ENGINE_BOARD_POWER=1`, the card's board power sampled at 4 Hz through every flight
  and reduced over its measured frames (the gate flies without the sampler; both sides here carry it).
- **Twice, hours apart**: four runs from 23:34 on 2026-12-02 and the two at three screens again
  from 03:02 on 2026-12-03 (all the second round's time allowed before the hand-back), each beside
  the night's other rows (agents' builds and device tests, the coordinators' flights). Round 1 flew
  through the base tree's tool, round 2 through the branch's own (`-Ddc` in place of the argument),
  so round 2 is also the new flight code flown for real.

## Round 1 (2026-12-02 23:34 to 2026-12-03 01:20)

The session unlocked throughout, so every flight is held to the unlocked sets. Every flight's own
machine state said busy: others' CPU 20 to 100 % at the flights' two ends (100 % at both ends of two
of the four endless flights at three screens), others' GPU 2 to 5 %, free physical memory 0.0 to
18 GB at the starts, and lock waits of up to ten minutes behind other rows' device tests, so the
four flights of a run spread over 8 to 30 minutes, not the gate's few. Board power over the
measured frames, A1/B1/B2/A2: erg-walk-1080p-rt 249/210/243/227 W, erg-walk-surround3-rt
453/443/459/464, endless-1080p-csm 74/72/73/71, endless-surround3-rt 105/117/124/109 (`nvidia-smi`'s
board power, another instrument than the owner's meter on the cable). The first flight of
each scene filled the scratch derived-data root at its load (the erg's two textures built to BC for
about three minutes); its measured frames come after the load, as every flight's do.

GPU total, A1 B1 B2 A2 (ms); the largest false difference d = mean(B) - mean(A) of any GPU line at
the median and at the p99, with the line's mean and, for the p99, the two sides' own spreads; and the
frame thread's `cpu_ms` median, A1 B1 B2 A2:

| | run | total median | total p99 | GPU median: largest \|d\| (mean) | GPU p99: largest \|d\| (mean; sides) | cpu_ms median |
|---|---|---|---|---|---|---|
| r1 | endless-1080p-csm | 0.986 0.993 1.002 0.988 | 1.656 1.665 1.699 1.688 | terrain_upload 0.011 (0.487) | terrain_upload 0.018 (1.173; sides 0.028, 0.025) | 0.430 0.601 0.446 0.587 |
| r1 | endless-surround3-rt | 4.477 4.446 4.467 4.462 | 5.644 5.679 5.799 5.709 | terrain_upload 0.017 (0.770) | tlas 0.108 (0.516; sides 0.008, 0.212) | 0.930 0.963 0.914 0.975 |
| r1 | erg-walk-1080p-rt | 0.703 0.708 0.712 0.711 | 1.089 1.029 1.051 1.046 | total 0.003 (0.707) | hw 0.103 (0.131; sides 0.203, 0.001) | 0.196 0.284 0.382 0.356 |
| r1 | erg-walk-surround3-rt | 3.871 3.862 3.872 3.861 | 4.881 4.868 4.856 4.872 | rt 0.002 (0.646) | rt_emit 0.202 (0.056; sides 0.000, 0.012) | 0.559 0.541 0.438 0.339 |

What it says:

- **A GPU median holds.** Over 126 lines of four runs, no GPU median's false difference passed
  0.017 ms, and no line of 0.1 ms or more had a false difference, or a side whose two flights
  differed, by more than 2.4 % of its mean, beside a CPU that others held at up to 100 %. The card's own work is what the
  GPU timer reads, and others' CPU barely reaches it. But a steady step exists: `terrain_upload`
  read 2.2 % higher in both B flights than in both A flights with each side within 0.004 ms of
  itself, which is why the floor keeps a relative part and a margin.
- **A p99 does not.** The chain passes' tails are two-moded (bench.md, "The desert's chain p99s
  are a share of a second mode"), and a pair's two flights of one side can sit in the same mode
  while the other side's sit in the other: `rt_emit`'s p99 on the erg at three screens read 0.056
  ms and 0.258 ms on sides each steady to 0.012 ms, and the endless walk's `tlas` p99 moved 0.212
  ms within one side. A floor wide enough to pass those (0.2 to 0.3 ms) is the absolute p99
  tolerance's size (+20 % + 0.4 ms) and would still turn one coincidence of modes into a red. **So
  a busy p99 over stays inconclusive**: the budget file holds no p99 floor, and `Test-FrameBudgetPair`
  leaves such a line unpaired.
- **The frame thread's median is the line that is over.** Every busy verdict of the night was
  `cpu_ms`'s median over its limit (the unlocked limits are 0.351 to 0.784 ms); the GPU lines were
  over in no median. It moved with others' CPU: false differences up to 0.058 ms (21 % of 0.276)
  and sides that disagree by up to 0.22 ms. The branch first gave it a floor equal to the absolute
  CPU tolerance (25 % + 0.1 ms); the second read took it out, since a floor that wide cannot tell a
  20 % regression from others' CPU (below), so the re-reads that follow, made against that first
  floor, are what it would have done, not what the committed file does.

Re-read as pairs through `tools/frame-budget.ps1 -FromSummaries` (A as previous, B as tip) against
that floor: `endless-surround3-rt` is **paired** (`cpu_ms` over in all four flights, 0.93 to 0.98
against a limit of 0.784, the sides steady and the difference -0.014 ms against a floor of 0.338);
`erg-walk-surround3-rt` stays **busy**, unsteady (its previous side read 0.559 and 0.339); the
other two **pass** outright, each line under its limit in one tip flight. None reads `pair-over`,
which on one binary would be a false red.

## Round 2 (2026-12-03 03:02 to 03:44)

The two runs at three screens again, through the branch's own `tools/frame-budget.ps1`; the
session unlocked, others' CPU 58 to 98 % at the flights' ends, others' GPU 2 to 3 %, free physical
memory 8 to 23 GB at the starts, lock waits of up to four minutes. Board power, A1/B1/B2/A2:
endless-surround3-rt 124/126/134/122 W, erg-walk-surround3-rt 433/402/415/428.

| | run | total median | total p99 | GPU median: largest \|d\| (mean) | GPU p99: largest \|d\| (mean; sides) | cpu_ms median |
|---|---|---|---|---|---|---|
| r2 | endless-surround3-rt | 4.448 4.444 4.430 4.415 | 5.625 5.669 5.630 5.706 | terrain_upload 0.012 (0.771) | resolve 0.033 (3.023; sides 0.005, 0.004) | 0.911 0.908 0.693 0.926 |
| r2 | erg-walk-surround3-rt | 3.857 3.853 3.860 3.866 | 4.880 4.966 4.919 4.906 | total 0.005 (3.861) | cull 0.197 (0.093; sides 0.013, 0.001) | 0.761 0.676 0.536 0.627 |

It agrees with round 1 on every point. The GPU medians' largest false difference was 0.012 ms (1.6 %
of the same 0.77 ms `terrain_upload`), the largest side spread 0.025 ms on a 2.29 ms resolve; the
erg's `cull` p99 sat 0.197 ms apart on two sides each steady to 0.013 ms, the same coincidence of
modes as round 1's `rt_emit`; and the frame thread's median moved by up to 12.8 % between sides,
with one flight (0.693) 0.22 ms under its side's other. Re-read as pairs, `erg-walk-surround3-rt`
is **paired** (`cpu_ms` 0.54 to 0.76 against a limit of 0.433, difference -0.088 against a floor
of 0.274) and `endless-surround3-rt` **passes**, its third flight under every limit.

## The floor, and what a pair completes

Every judged GPU median of every run-pair, read again from the rounds' per-line tables (92 lines of
six run-pairs; the second reader's scratch analysis, the records read as data). On the 16 lines of
0.5 ms or more:

| round | run | line | mean (ms) | false difference d | sides' spreads |
|---|---|---|---|---|---|
| r1 | endless-surround3-rt | terrain_upload | 0.770 | -0.017 ms, 2.18 % | 0.52 %, 0.08 % |
| r2 | endless-surround3-rt | terrain_upload | 0.771 | -0.012 ms, 1.56 % | 1.88 %, 0.07 % |
| r1 | endless-1080p-csm | total | 0.987 | +0.010 ms, 1.04 % | 0.25 %, 0.91 % |
| r1 | endless-surround3-rt | resolve | 2.309 | +0.011 ms, 0.46 % | 0.37 %, 0.27 % |
| r2 | endless-surround3-rt | resolve | 2.289 | +0.010 ms, 0.45 % | 0.99 %, 1.09 % |
| r1 | erg-walk-1080p-rt | total | 0.707 | +0.003 ms, 0.45 % | 1.15 %, 0.67 % |
| | the other ten (`rt`, `total` and `resolve` of the three-screen runs) | | 0.65 to 4.47 | 0.34 % or less | 0.76 % or less |

On the 76 lines under 0.5 ms the largest false difference was 0.011 ms (`terrain_upload` of
`endless-1080p-csm`, 0.487 ms) and the largest side spread the same 0.011 ms. Twice the largest
relative difference on the lines of 0.5 ms or more is 4.4 %, rounded up 4.5 %, and twice the largest
absolute one below is 0.021 ms, so neither term of the committed floor can be tightened from this
data alone; together they hold every measured line with a margin of more than two (on the 0.770 ms
`terrain_upload`, 0.043 ms against 0.017). **The budget file's `tolerance.pair` holds that GPU
median floor, 3 % + 0.02 ms, and nothing else**: no p99 (above), and no CPU line, since a floor
that passes the frame thread's own false differences (21 % and 13 %) would pass a regression of
20 % on a busy machine, which a budget exists to catch; a CPU line over in both tip flights stays
inconclusive, its pair's difference said ([ADR-0085](../adr/0085-a-busy-budget-run-is-judged-by-a-pair.md)).
`tolerance.pair.chain_most` (3) bounds how many merges in a row one run may rest on pairs.

Over the six runs flown as pairs on the two rounds, the pair as the branch first committed it
(with a CPU median floor) completed or passed five and left one inconclusive; both runs it
*completed* were completed by `cpu_ms` alone, so under the committed floor those two stay
inconclusive, and the GPU lines, over in no busy flight of either night, completed nothing: what a
pair completes on the gate is still to be seen on real binaries. None read `pair-over`, which on one
binary would have been a false red. What would move the floor: the overlook's and the static
world's floors (owed), a pair flown by a gate with its flights back to back (narrower, if anything,
than these spread over up to half an hour each), and a quiet night's floor, which nobody needs,
since a quiet flight is held to the absolute budget.

## The frame thread: which statistic might hold (for T277)

The frame thread's per-frame `cpu_ms` from every flight's records (1,201 or 7,201 frames each), at
the 10th and 25th percentiles and the median; the false difference d = mean(tip) / mean(previous) - 1
of each run-pair, and each side's own spread, relative:

| round | run | p10 d (sides) | p25 d (sides) | median d (sides) |
|---|---|---|---|---|
| r1 | endless-1080p-csm | +0.5 % (6.7, 5.1) | +0.7 % (10.7, 8.4) | +2.9 % (31.0, 29.7) |
| r1 | endless-surround3-rt | -12.9 % (5.3, 18.4) | -6.4 % (4.4, 11.1) | -1.5 % (4.7, 5.3) |
| r1 | erg-walk-1080p-rt | +6.8 % (35.7, 22.7) | +17.6 % (42.2, 30.2) | +20.9 % (58.1, 29.5) |
| r1 | erg-walk-surround3-rt | +11.8 % (42.9, 18.9) | +12.5 % (42.1, 16.1) | +9.0 % (48.9, 21.1) |
| r2 | endless-surround3-rt | -4.9 % (0.3, 9.9) | -9.9 % (3.3, 16.5) | -12.8 % (1.7, 26.8) |
| r2 | erg-walk-surround3-rt | -14.4 % (24.1, 23.4) | -12.1 % (24.8, 23.2) | -12.7 % (19.3, 23.1) |

The 10th percentile is the best of the three (largest false difference 14.4 % against the median's
20.9 % and the 25th percentile's 17.6 %), and none holds: the sides of one binary moved by up to
43 % at every statistic, so the wall time of a pinned thread beside others' CPU is not a quantity a
pair can hold. Row T277 starts from the 10th percentile and from what does not move with others'
work: the thread's own CPU time or cycles rather than its wall time.