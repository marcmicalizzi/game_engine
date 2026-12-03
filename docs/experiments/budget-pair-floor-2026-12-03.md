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
  and sides that disagree by up to 0.22 ms. Its floor is the absolute CPU tolerance's own (25 % +
  0.1 ms), so a pair never passes what a quiet flight's limit would not, and a side that moves more
  than that makes the pair unsteady.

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

Over the six runs flown as pairs on the two rounds, the pair completed or passed five and left one
inconclusive (unsteady on the frame thread), where 17 of the 24 flights, each judged alone as a
gate's flight is, were busy and so inconclusive; none read `pair-over`, which on one binary would have been a
false red. The budget file's `tolerance.pair` holds a GPU median floor of **3 % + 0.02 ms** (more
than twice the largest false difference either round measured on every line), a CPU median floor
of **25 % + 0.1 ms** (the absolute CPU tolerance; the false differences reached 21 % and 13 %), and
**no p99**. What would move it: the overlook's and the static world's floors (owed), a pair flown
by a gate with its four flights back to back (narrower, if anything, than these spread over up to
half an hour each), and a quiet night's floor, which nobody needs, since a quiet flight is held to
the absolute budget.
