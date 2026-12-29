# The card's occupancy by pass

**The gate records how much of each pass the card works and how much it waits** (roadmap T260; the
owner, 2026-11-30 and 12-01: the Nsight counters by pass, issue rate and warp slots in flight, are
the measure to track for drift on each gate or every few; watts are the glance and a one-sided
tripwire, since a low draw says something holds the card back and a full draw does not say the card
is as busy as it can be). Right after the budgets' front step, flown or carried, and before the
Linux leg and the other builds start, so in the same quiet minutes, the gate runs
`tools/gpu-pass-metrics.ps1 gate -Out <Logs>/<batch>-occupancy -Preset msvc-release`:

- **What flies**: the budget file's `occupancy` list (`content/budgets/frame-budgets.json`; the
  format is [bench](../subsystems/bench.md#frame-budgets)'s), each entry a budget run's scene and
  path (`run`) at a size, repeats, warm-up and settings of its own, the run's flags first and the
  entry's after them, a capture window (`delay_s`, `duration_s`) and the wrapper's quiet check
  (`quiet`). Today one: `static-4k-rt-bounce`, the static world's walk at 3840×2160 with the owner's
  settings (traced primaries and shadows, the bounce with its guide and memory, accumulation,
  micromaps), because it is the one budget scene with traced primaries, so the passes the forest
  spends its standing frame in (`trace`, the bounce's two, the resolve, `accumulate`, the structure
  builds; [the forest by pass](../experiments/frame-waits-on-the-card.md#the-forest-by-pass)) are each
  on the card, in a scene that loads in seconds. A raster scene (the overlook, the desert) would
  measure passes the owner's settings do not run.
- **How**: each entry is `record`ed (engine-view offscreen under `nsys profile`, the frame records
  with the zones' starts, `renderer.frame.zones`), the GPU lock taken by the tool for that one
  flight as the budgets take it, never by the gate. **Inside that one lease and before the capture,
  a warm-up** flies the same settings for `warm_frames` frames (10) with no capture (`record
  -WarmFrames`), because nsys opens its window at a fixed `delay_s` after the launch and a binary
  whose resolve changed compiles its largest pipeline cold for minutes (five and a half on the
  forest's, 2026-11-30): without it the window would hold the compile and no frame. The lease is
  therefore one declared 20 minutes, which the cold compile needs and a warm driver cache returns
  in seconds. Then `read -ZonesJson`, the read by starts
  ([bench](../subsystems/bench.md#the-frames-gpu-metrics-by-pass)), keeps the by-zone table as
  `<id>/read.txt` and as data, `<id>/occupancy.json`: per zone its milliseconds a frame, share of the
  frame, instants, SM issue and warps in flight (median and 10th to 90th), pixel, compute and vtg
  warps, SMs active, DRAM read and write, beside the tie's words (checked or not). The board's watts
  and the card's clocks over the measured frames are beside it (`power.json`, T259's sampler in `record`; T275).
- **A recorded column that decides only through its limits.** The verdict's `occupancy` holds
  `recorded`, its `state` over the flights' limits (T262, below), the step's exit and seconds, its
  folder, and per entry its `state`, table and `limits`; it has no state among `states`, is red only
  when a pass is past its limit on a quiet machine, and the console prints one line a flight
  (`OCCUPANCY <id>: recorded: <n> frames of <ms> ms, tie checked; <zone> <ms> (<issue>% issue / <warps>% warps), ...`).
  An entry that did not record says why in one line: `not run` (the capture tool absent; nsys
  refusing for a permission, its own line kept, never retried, never elevated, no registry write;
  the machine not quiet within the wait below, or not quiet at the launch, checked once more inside
  the lock after the warm-up; the card's
  lock not had within 30 minutes, `lock_timeout_minutes`, where the budgets wait the lock's four
  hours; no flight named), `no frames` (the capture held no frame the
  read by starts could deal, with the read's sentence), or `failed`. `-Skip occupancy` leaves the
  step out (`skipped`, "skipped by the caller"); when the budgets are not flown, skipped by `-Skip
  budgets` or after a failed release build (the gate's own or a follow-up's), the column reads
  `skipped` with that reason rather than being absent (T266). A `-Completes` flies it when it flies
  the budgets and otherwise keeps the earlier verdict's record.
- **A bounded wait for a quiet machine, outside the lease** (T266). The flight's own check looked
  once, inside the lock and straight after the warm-up, and read `not run` at every gate by day
  beside the owner's own session. So before the lock is asked for, the step looks at the machine by
  the same three figures (physical memory free, the card's busy share, the card's memory free; the
  entry's `quiet`, else `record`'s defaults) every `quiet.look_s` (30) for at most `quiet.wait_s`
  (300) and flies at the first quiet look. The entry's `quiet_wait` says how long it waited, how many
  looks, what each saw (`seen`: seconds, the three figures, quiet or not) and what it needed; a wait
  never quiet is `not run` with the last look in its reason, and the lock is never asked for; a flight
  that waited says so on its console line (`recorded (after <s> s and <n> looks for a quiet
  machine)`). The check inside the lease stays. Held by `tools.gpu_pass_metrics` (busy twice then
  quiet, never quiet, no nvidia-smi) and a scenario gate's flight on a card never quiet. A throw in the gate's own half of the step is
  `recorded: failed` with its message, and the gate goes on. Nothing bounds an engine-view flight
  that never ends but the flight itself, as for the budgets: the wrapper never kills it, so the
  lock is not released under it.
- **The raw files do not outlive the step.** A capture (`.nsys-rep`) and its export (`profile.jsonl`,
  the `.sqlite` that `nsys stats` makes under `read -Stats`, which the step never asks for since T287,
  a refused run's `.qdstrm`) hold the capturing process's whole
  environment (`record` scrubs names that read as secrets; the rest is in them), so the step deletes
  them in a `finally` on every way out, a failure included, and each entry names what it deleted and
  how many bytes; the gate sweeps the folder again after the step and names, in
  `raw_left_by_the_step`, anything it had to delete itself (`Remove-CaptureRaw`,
  `tools/lib/Gate.psm1`). The frame records, the read, the table, the power file and the wrapper stay.
  A gate stopped or killed while nsys writes leaves its report, so **every gate first sweeps each
  `*-occupancy` folder of its `-Logs`**, whether or not it flies the step, and names what it deleted
  in `occupancy_raw_swept_at_start`; a `-Logs` no later gate uses keeps what a stopped one left.
- **A limit per pass** (T262; below, "The limit per pass"): a flight whose budget entry carries
  `limits` is judged, and the column's `state` is `red` (a pass past its limit on a flight whose
  own summary says quiet, the gate's red, named `occupancy`), `inconclusive` (the same on any other: it holds
  nothing, has no state among `states` and never makes the gate's exit 4), `green`, or `none` (no
  limits, nothing dealt).
- **What it costs a gate** (2026-12-01, T260's flights of its slot's `msvc-release` engine-view, the
  machine shared with other rows' forest flights and builds, so every figure an upper bound):
  inside its one lease, a warm-up of 3.4 s on a warm driver cache, then the flight and nsys writing
  its report, 33 to 37 s (the load about 1.3 s, three repeats of the 24 s path at about 4.05 ms a
  frame on the card, the window 8 s at 2 kHz: 191 to 196 MB of report and export, deleted); then the
  read, 118 to 164 s, off the card. **The whole step took 171 s** on the flight that waited 7 s for
  the lock, under the six minutes aimed at, plus the wait for the lock when someone else holds the
  card (17 minutes for the second flight tonight; none at a gate's front on a free card) and, when the batch changed the resolve, its cold compile
  in the warm-up (minutes on the forest's pipelines; not measured on this scene). The read is most
  of it and scales with the window: `duration_s` is the lever.

**The first flights, and the floor between three of them** (`static-4k-rt-bounce`, one binary
flown three times, 2026-12-01 22:23, 22:51 and 22:55, beside 69 to 82 % of others' CPU; each tied
by the labels' resolve ranges, 1,366 to 1,466 recorded frames matched, spread 0.009 to 0.010 ms;
the frame 4.045, 4.073 and 4.087 ms on the card; the board 439, 447 and 439 W at the median, 99 %
busy; issue and warps in flight are the median share of the peak, %):

zone | ms a frame | SM issue | warps in flight | DRAM read
---|---:|---:|---:|---:
resolve | 1.639 / 1.633 / 1.641 | 26 / 26 / 26 | 20 / 20 / 20 | 3 / 2 / 3
accumulate | 0.701 / 0.700 / 0.751 | 54 / 53 / 48 | 53 / 52 / 48 | 21 / 20 / 19
trace | 0.653 / 0.686 / 0.655 | 11 / 11 / 11 | 58 / 58 / 55 | 1 / 1 / 1
gi sample | 0.369 / 0.368 / 0.373 | 25 / 25 / 25 | 38 / 38 / 37 | 11 / 11 / 11
gi fold | 0.102 / 0.101 / 0.107 | 19 / 19 / 19 | 32 / 32 / 28 | 7 / 7 / 7
tlas | 0.071 / 0.071 / 0.071 | 7 / 6 / 6 | 34 / 34 / 33 | 1 / 1 / 1
motion | 0.069 / 0.069 / 0.069 | 21 / 20 / 20 | 51 / 51 / 51 | 10 / 10 / 9
blas | 0.063 / 0.063 / 0.063 | 12 / 12 / 11 | 33 / 32 / 30 | 4 / 4 / 4

The floor: the resolve, the bounce's sample, the builds and `motion` within 1 % in milliseconds and
one point in issue; `trace` 5 % and `accumulate` 7 % in milliseconds, `accumulate` six points in
issue and five in warps (the third flight, beside the busiest CPU), and `gi fold` four points in
warps. The limit per pass sits outside that and more (below). What it says is what the forest says at a quarter of the cost:
the resolve holds 40 % of the frame at a fifth of the warp slots, `trace` fills 58 % of them and
issues on 11 % of cycles (waiting on traversal), `accumulate` is the one pass that issues on half
its cycles. A quarter of the instants fall between frames (the frame thread's gaps at 4 ms).

## The limit per pass

**Seven flights of one scene, and what moves between them** (roadmap T262). T260's three above
(its slot's binary, 2026-12-01 at 22:23 to 22:55, beside 69 to 82 % of others' CPU); the first gate's
step (b82, 2026-12-02 at six, main's code, its own quiet check); and three the coordinator flew
through the gate's own command that night on a machine the step's own check called quiet (21:42, 21:45 and 21:49, the gate
worktree at main's code, read from their `occupancy.json` alone). A zone's milliseconds are its time
over the read window divided by the window's 1,317 to 1,466 frames, a mean; its shares are medians
over the window's instants; the tie checked by the labels in each:

zone | ms: T260 ×3 / b82 / quiet ×3 | SM issue % | warps in flight %
---|---|---|---
the frame | 4.045 4.073 4.087 / 4.107 / 4.532 4.690 4.578 | |
resolve | 1.639 1.633 1.641 / 1.628 / 1.763 1.817 1.787 | 26 26 26 / 26 / 25 24 25 | 20 in all seven
accumulate | 0.701 0.700 0.751 / 0.795 / 0.893 0.940 0.909 | 54 53 48 / 48 / 46 44 45 | 53 52 48 / 50 / 47 45 46
trace | 0.653 0.686 0.655 / 0.653 / 0.717 0.732 0.718 | 11 11 11 / 11 / 11 10 10 | 58 58 55 / 52 / 48 51 49
gi sample | 0.369 0.368 0.373 / 0.369 / 0.427 0.440 0.433 | 25 25 25 / 25 / 24 24 24 | 38 38 37 / 37 / 35 35 34
gi fold | 0.102 0.101 0.107 / 0.106 / 0.118 0.120 0.116 | 19 19 19 / 20 / 19 18 18 | 32 32 28 / 31 / 30 31 28

The board drew 439, 447 and 439 W, then 447, then 426, 418 and 418, at 98 to 99 % busy;
the card's memory in use was 6.4 GB at the gate and 8.0 to 8.5 GB that night (others' allocations
included). **Within one session the floor is narrow**: the three quiet flights hold every pass
within 2 to 5 % in milliseconds and three points in issue and warps, and `accumulate`'s spread there
is 5 % and two points of issue against T260's 7 % and six beside a busy CPU, so most of that spread
was the machine's. **Between sessions it is not**: the same code read every pass 8 to 19 % slower
that night than at six in the morning (the frame 10 to 14 %), at 5 to 7 % fewer watts, on a machine its own check called quiet,
and `accumulate` 34 % from its fastest flight to its slowest (0.700 to 0.940 ms) while its issue fell
ten points. A limit set on one session's floor would turn a later gate red by the hour. The shares
move less: the resolve's warps are 20 % in all seven and its issue 24 to 26, `trace`'s issue 10 to 11.

**The limits** (`limits` in the budget file's occupancy entry, set from those seven): the frame and each
zone of 0.1 ms or more at most a tenth past the slowest milliseconds seen (the frame 5.159, the
resolve 1.999, `accumulate` 1.034, `trace` 0.805, `gi sample` 0.484, `gi fold` 0.132), its SM issue
and warps in flight at least three points under the lowest seen (the resolve 21 and 17,
`accumulate` 41 and 42, `trace` 7 and 45, `gi sample` 21 and 31, `gi fold` 15 and 25).
`tools/gpu-pass-metrics.ps1`'s `Test-OccupancyLimits` judges a recorded flight: a zone or the frame
past its milliseconds is over, and a share under its limit in a zone that is over is counted with it;
**a share under its limit at milliseconds within theirs is named as a fall at the same milliseconds**,
as a fall in watts is ([bench](../subsystems/bench.md#the-cards-watts-beside-a-flight)), and holds
nothing; a zone the limits name that the table lacks is named under `missing`. **Over is red only
when the flight's own summary calls the machine quiet** (roadmap T276): the last line of the
flight's frame records, read as `tools/frame-budget.ps1` reads a budget run's (the harness's `quiet`:
others' CPU and the card's use at both ends of the flight and another's lock; [bench](../subsystems/bench.md),
"Measuring on a shared machine"). `quiet` false, the field absent, or a summary that cannot be read
is over beside a machine not known quiet, `inconclusive`, never red on a guess; the entry's
`limits.quiet_why` quotes the summary's state as the budgets say it (`busy, session ... (start 32.8%
others, GPU 5%; end ...)`). The wrapper's CPU stamps in `state.txt` stay recorded figures and decide
nothing. The three flights of 21:42 to 21:51 were not quiet by this field (others' CPU 19 to 33 % at
a flight's start, against its 10 %), nor were T260's beside 69 to 82 %, so the seven flights' figures,
and the limits set from them, are upper bounds. A red occupancy is a red like any other:
`tools/after-gate.ps1` refuses the verdict and a `-Completes` refuses to fold it, so it takes a new
gate. The console line carries it (`...; limits RED: resolve 2.100 ms over its 1.999; the machine:
the flight's summary: quiet, ...`, `limits inconclusive: ...; the machine: ...`, or `limits green;
named: trace warps in flight 40% under its 45% at the same milliseconds`), and a figure the table
does not hold reads `n/a` there, never `0%`. Held by `tools.gpu_pass_metrics` (synthetic entries over
each outcome: quiet and over red, not quiet or no field and over inconclusive, quiet and within
green; the summary read for each; the budget file's own limits judging all seven flights green) and
`tools.gate_scenarios` (a red step making the gate red by name, an inconclusive one leaving it green,
a flight judged through the real tool, whose stand-in summary has no `quiet`).

**What the limits do not settle.** A slowing under a tenth past the slowest session is read by eye
against the table above, and so is `accumulate`'s: its milliseconds and issue moved further between
sessions than any other pass, more than its spread within one, so three flights in one session do
not settle it. What would: the card's clocks beside each flight, which the board-power sampler reads
since T275 ([a session's shift or a slowing](#a-sessions-shift-or-a-slowing)), and three flights at
each of two hours with nothing else resident on the card, so a session's shift is told from a
binary's; those flights, and the limits refit from them, are still owed (T275). Refit the limits when
a binary moves a pass on purpose, with the flights that show it, in the commit that moves it.

**The first red, and what it was** (gate b88, 2026-12-08; roadmap T327). `accumulate` read 1.040 ms
over its 1.034 on a flight its summary called quiet (issue 39 % against 41, warps 41 % against 42),
with every other step green. The batch had not touched the pass, neither its shader nor its code,
and over the flight's 4,323 frame records its **median** was 0.779 ms against 0.776 in gate b87's
flight. The limit judges the window's mean, and two things move that mean and leave the median:

- **Two runs of slow frames early in a flight**: about 105 frames near 2 ms from two and a half
  to three seconds after the first frame and about 170 near 1.1 ms 2.4 s later, in the first repeat
  of gates b85b to b88's flights (the third of b85's) and of four flights flown without the profiler.
- **A state a flight is in or is not**, in which between a fifth and a third of the frames, singly,
  take the pass 0.95 to 1.25 ms with the other zones no slower on that frame. Gates b85b and b88
  were in it (667 and 698 single slow frames a flight), b85 and b87 were not (22 and 107); b85 and
  b85b flew three hours apart on one day and read 0.769 and 1.011 ms.

The same hour, batch 87's kept binary and the gated tip's flew the flight without the profiler,
main, tip, tip, main, both copied out and on one scratch `--ddc` root after a flight each to fill
it (the card 3 to 5 % busy before each, 411 to 418 W in flight): the pass's median 0.784, 0.771,
0.779 and 0.783 ms, the first repeat's mean 1.002, 0.987, 0.996 and 0.978, and all four in the
state. So a session's state that main's binary shared passed the limit, as "Between sessions it is
not" above says one would, and the merge past it was the owner's, by hand. What the step lacked is
what the budgets have: a pair against the kept binary before an over is read (T327, next section).
What the two runs and the state are is R341's.
R341 read them on the static world without the profiler in the frame-waits page's
[section 15](../experiments/frame-waits-on-the-card.md#15-accumulates-slow-frames-on-the-static-world-r341-batch-89-2026-12-08)
(two early runs at a fixed time from the process's first frame, single slow frames on a 97.9 Hz beat
that is not the frame's, and the stalls of the gate's profiled flights, none shown to be the pass's
own work), and what it left, two choices for the owner among them, is carried by roadmap R342.
The opposite case, every pass of a frame up by a like amount, is what the frame budgets record of a
flight as its common rise ([bench](../subsystems/bench.md#frame-budgets), "A common rise, read from
the flight's own records"; it decides nothing, and this step does not read it): by that rule the
state above is no common rise.

**The second red, and the first read with its pair** (gate b92, 2026-12-12; roadmap R395). `gi sample`
read 0.567 ms over its 0.484 on the gate's first flight, which its summary called quiet (33 GB free,
the card 0 % busy before it), with the budgets and every other step green; the nine gates before it
that flew the step had read the pass between 0.370 and 0.440 ms. This was the first quiet over flown with `-BudgetPrevious`,
so the step flew its pair straight after (next section): batch 91's kept binary, the tip, the tip, the
kept binary read **0.371 ms on all four**, and the column stayed red as a quiet over does. What the
red flight held that the four did not:

- **Idle time inside the pass's range.** The pass was dealt 1,551 of the profiler's instants against
  1,043 to 1,057 in the pair's flights, and a tenth or more of them showed no issue at all (issue's
  10th percentile 0 % against 23 %; its median 24 % against 25 %). The extra third of a pass is the
  card waiting between the pass's two labels, not the pass's shading running slower.
- **`accumulate` shorter by 0.11 to 0.21 ms**: 0.773 ms against 0.884 to 0.981 in the four, the
  other passes within a hundredth (resolve 1.632, trace 0.651, the frame 4.284 ms).

Unlike the first red, **the batch had touched this pass**: R284 dropped `NonUniformResourceIndex` at
the bounce's ray query (`gi_update.slang`, one token, with the resolve's, the hit shading's and the
path tracer's). The tip's two later flights matched the kept binary's to the thousandth, so the
change is not what the flight read; and the red flight was the first recorded run after that shader's
first compile at the driver (the step's warm run made it), which nothing here tested, because the
state cannot be made again without the driver's cache folders, which no tool of ours touches. The
merge past it was the owner's, by hand, on the pair's reading. What the idle time is, and whether a
tip's first flight after a shader's first compile reads differently from its second, is R395's.

## An over judged by a pair

**With `-BudgetPrevious`, a flight over its limits is flown again as a pair against the kept binary**
(roadmap T327; `tools/gpu-pass-metrics.ps1 gate -Previous`, which the gate passes the same folder the
budgets pair against). Only an over: a flight within its limits, or one that recorded nothing, flies
nothing more, and a gate without the flag decides and prints exactly as before (its files only gain
an empty `pair` an entry and an empty `pair_chains`). **A quiet over stays red whatever its pair**
(point 1 below, the owner's choice not yet made): its pair is flown and recorded as evidence, and only
a busy over's inconclusive is settled by one.

- **What is flown**: the budgets' pair ([ADR-0085](../adr/0085-a-busy-budget-run-is-judged-by-a-pair.md),
  `Get-PairFlights`): one unjudged warm-up flight of the kept binary, then kept, tip, tip, kept. Each
  is a `record` of its own under its own GPU lock with the gate flight's settings, warm-up frames,
  capture window and quiet check, after the step's bounded wait for a quiet machine, and each but
  the warm-up is `read` by starts. **The profiler is on every side**, so a capture's own cost (53 to
  78 W and up to 2 % of a frame on the forest) is in both sides and never one side's; the gate's own
  flight is not a side, as the budgets' front flight is not. Every side is given the tree's
  derived-data root (`--ddc <tree>/ddc`): a binary copied out of its checkout finds none and decodes
  its textures ([bench](../subsystems/bench.md), "a pairing that lied"). Each flight's folder is
  `<id>/pair/<flight>`, its raw files deleted as the gate flight's are.
- **What it judges**: the limits' own lines, each flight's table read as `Test-OccupancyLimits` reads
  it (`Get-OccupancyLines`): the frame's milliseconds, each limited zone's milliseconds (the window's
  mean), and its SM issue and warps in flight (the window's median share), a share over only in a
  zone past its milliseconds. Each flight is an upper bound, so **a line under its limit in either tip
  flight is under it**, and a pair with no line over in both tip flights is `pass` (a line one tip
  flight's table lacks is read as over there, as the budgets read one, and is `unpaired`). Each line over in
  both is the budgets' `Get-PairLineState` at the budget file's own floor, `tolerance.pair.gpu.median`
  (3 % + 0.02 ms of the kept binary's mean): `unsteady` when the two kept flights or the two tip
  flights differ by more than the floor, `dearer` when steady and the tip's mean is over the kept
  one's by more than it, `within` otherwise, and `unpaired` for a share, since the file holds no
  floor for one (its difference is still said). Any dearer line is `pair-over`; else any unsteady or
  unpaired is `busy`; else `paired`. **A chain of pairs has an end**: a kept binary whose flight
  already rests on `tolerance.pair.chain_most` (3) pairs in a row pairs nothing more (`busy`, saying
  so; a budget file with no `chain_most` pairs nothing, as the budgets'). The chain rides in the
  budgets' map as `occupancy:<id>` (`Merge-OccupancyPairChains`), so `tools/after-gate.ps1` keeps it in
  `kept.json` with the budgets' own; a flight whose column a pair turned green
  (`paired` over a busy over) is one more than the kept binary's, a quiet red never lengthens a chain
  whatever its pair read, and a flight within its limits by itself is not named. A pair whose flights
  recorded no table, or flew in more than one session state, is `busy`, saying which.
- **"Not the change's", by hand**: for each line over in both tip flights, take the two kept and two
  tip numbers from `<id>/pair/<flight>/occupancy.json`; the floor is `f = 0.03 × (k1 + k2) / 2 + 0.02`
  ms; the pair is steady when `|k1 - k2| <= f` and `|t1 - t2| <= f`, and the over is not the change's
  when it is steady and `(t1 + t2) / 2 - (k1 + k2) / 2 <= f`.
- **The states are the budgets' pair's, and no new one** (`Resolve-OccupancyPairState`). Over a
  **quiet** over (the limit's red) the column stays red whatever the pair reads, as ADR-0085 decision
  2 keeps the budgets' quiet over: a `pass` or `paired` there is recorded and printed as what the pair
  read, with the line saying the column is red because the over was quiet and the merge is the
  owner's (`Get-OccupancyPairHeld`; the gate's `OCCUPANCY RED:` line, `Get-OccupancyRedWhy`). Over a
  **busy** over (the limit's inconclusive) what a pair settles decides the column, `pass` and `paired`
  green and `pair-over` red; what it cannot settle (`busy`) leaves it inconclusive. The
  kept binary is read as the budgets read it (`Read-KeptBinary`): its `kept.json`, its budgets
  decided green, its `engine-view` the bytes the record names; one that is not a reference flies
  nothing, leaves the limit's state and says why. **A binary merged by hand past an occupancy red is
  no reference for this pair** (T328, 2026-12-16): `kept.json` keeps the kept gate's occupancy
  column (`occupancy.recorded` and `.state`, written by `tools/after-gate.ps1`), and
  `Read-KeptBinary`'s `OccupancyOk` is false when that state was `red`, or when the record keeps no
  column (one written before T328, which cannot say it was not red; a gate whose kept binary was
  recorded before T328 pairs no occupancy over for that reason: the limit's own state stands, so that
  gate is unmeasured there, never newly red, and the next merge's `tools/after-gate.ps1` heals it,
  provided it is the merged tree's copy that runs, since an older copy writes no column again). Until T328 batch 88's binary, merged past its occupancy
  red, would have been a reference. A column with no state (skipped, not run, no limits) or an
  inconclusive one is not refused; a step that threw after judging keeps the state it judged, so a
  `failed` record holding `red` is refused, and the budgets' pair reads none of it.
- **The verdict**: each paired entry's `pair` holds `against` (the kept binary as `Read-KeptBinary`
  says it), `kept_sha256`, `verdict`, `why`, `chain`, `rows` (line, statistic, the kept and tip
  numbers, the difference, the floor, the state), `flights` (each flight's state, why, session,
  quiet wait and raw files deleted), `state_before` and `state`; the step's `pair_chains` names the
  flights whose column a pair turned green. The console prints `OCCUPANCY <id> pair against <the kept
  binary>: <verdict>, the column <state> (the limit read <state>); <why>`, the why ending, over a quiet
  over the pair read as `pass` or `paired`, with `the column stays red: ...` and that the merge is the
  owner's; then one `OCCUPANCY <id> pair:` line a
  row, `<line> <stat> previous <k1>, <k2>; tip <t1>, <t2>; tip - previous <d>, floor <f>: <state>`.
- **What it costs**: on an over only, five records and four reads beside the gate's own, about 13
  minutes on T260's figures (a record about 40 s under its lock, a read 118 to 164 s off the card),
  plus each flight's wait for the lock and for a quiet machine.

**The proof** (2026-12-08, 20:15 to 20:32, the step driven end to end through the tool with both
sides batch 88's kept binary, copied out twice, and a scratch copy of the budget file holding
`accumulate` to 0.5 ms with no share limit, so that the flight was over and the pair flew; the
committed limits did not move). The gate's flight read `accumulate` at 1.030 ms on a machine its
summary called busy (others' CPU 28 % at the start, 36 % at the end), so the limit read
inconclusive; the pair read `paired` and the column green: `accumulate ms: previous 1.076, 1.061;
tip 1.078, 1.036; tip - previous -0.012, floor 0.052: within`. All five flights flew unlocked and
in R341's state (the pass at 1.04 to 1.08 ms, issue 39 to 40 %), the board at a median of 415 to 430 W
and 98 to 99 % busy. The step took 978 s: the gate's flight 51 s to record and 138 s to read, the
pair about 13 minutes; the six captures' raw files (902 MB) were deleted and none was left. **Read
again against the committed limits**, the same tables say something else: the gate's flight is
green (1.030 under 1.034, its issue of 40 % named as a fall), and the pair, both of whose tip flights
are over (1.078 and 1.036, issue 39 and 40 % under 41), is `busy`: its milliseconds within, its issue
`unpaired`. The proof flew before the quiet over was held red (point 1); a busy over paired is green
under either form, so its reading stands. A quiet flight in the state b88's red was in keeps its red
under the built form whatever its pair, and its pair here would be `busy` besides, by the share's
want of a floor (point 4 below), with the pair's milliseconds saying the binary did not move.

Held by `tools.gpu_pass_metrics` (the lines a pair reads; `pass`, `paired`, `pair-over`, unsteady, a
share unpaired, a zone one tip flight lacks, the chain's end with and without `chain_most`, a flight
with no table, two session states, no floor; a quiet red
that stays red with a `paired` pair and writes no chain, a busy over a `paired` pair turns green with
its chain one more; three kept folders that are no reference, each leaving the limit's state, and
two the budgets would take, one merged past an occupancy red and one recorded before T328, which
fly nothing for this pair) and
`tools.gate`'s unit part (the pair's console lines under a comma culture, the chains' ride in the
budgets' map with none for a quiet red, the `OCCUPANCY RED:` line's why); the record's occupancy
column, written and read, by `tools.frame_budget` and by `tools.gate`'s after-gate case (T328).

## A session's shift or a slowing

**With a red in hand, read the clocks before the shader** (roadmap T275, 2026-12-27). Each flight's
`board_power` carries the card's clocks beside its watts over the measured frames
([bench](../subsystems/bench.md#the-cards-watts-beside-a-flight)). **They decide nothing yet**: no
limit, state or exit code reads them, and a red stays red whatever they say. They say where to look.
How far the clocks over the frames move between two sessions here has not been measured: of the seven
flights the limits were set from, only an instant of the SM clock at a flight's start was read (2,655
to 2,692 MHz of 3,090 in the slow session's three, row T275), so whether the slow session ran at lower
clocks than the fast ones is not known.

- **Where they are.** In the verdict, each occupancy entry's `board_power`, which is the flight's
  `power.json`: `sm_clock_mhz` and `memory_clock_mhz` (median, `p10`, `p90`, `count`), beside `watts`.
  `clocks_absent` says why one is missing, and a missing clock is no evidence either way. A pair's
  flights each keep a `power.json` in `<id>/pair/<flight>`. The last line of a flight's `frames.jsonl`
  has the SM clock at its two ends, `gpu_sm_clock_mhz` in `machine_state.start` and `.end`: two
  instants outside the frames, the start's an idle card's where nothing was drawn before it, so read
  the medians first.
- **What to hold them against.** The kept binary's two flights when a pair was flown, which are the
  better reference, being of the same hour; else the same entry of the last green gate. Never a flight
  without the profiler, whose cost is in every one of these.

**This table is reasoned and not measured**: no flight has been read with it yet, and the flights T275
still owes are what would confirm or correct it.

the flight against its reference | how it reads
---|---
every pass slower, though not all by one share (8 to 19 % by pass in the one shift recorded under "The limit per pass", `accumulate` more); the SM or the memory clock's median lower; fewer watts | **a session's shift**: the card ran slower under the same work
one pass or a few slower and the others where they were; the clocks the same | **a slowing** of those passes: the binary's, or a state of that pass (the two reds above); the pair tells which
every pass slower; the clocks the same | not the clocks: something every pass shares, as the binary, the scene, the settings or another program on the card; the pair tells whether it is the binary
the clocks lower; the watts the same or higher | not told by the clocks: a card at its power or heat limit lowers its own clock, and a binary that works it harder can bring it there; the pair tells

**How much a clock can explain.** A pass that waits only on the shader cores takes time in inverse
proportion to their clock, and one that waits on memory grows by less for the same fall, so an SM
clock that fell from `c0` to `c1` explains a pass's milliseconds up to about `c0 / c1` times the
reference's; the memory clock is read the same way for a pass that waits on it. This is arithmetic
and not a measurement. A pass slower than both allow is not shown to be the binary's by that: in the
shift recorded above `accumulate` moved further than every other pass (0.700 to 0.940 ms from its
fastest flight to its slowest) with the code the same. When every pass is slower and one is slower
still, the pair against the kept binary tells, before anyone reads that pass's shader. A flight whose
`p10` stands well under its median changed clock on the way, and its passes' means hold both.

## What the owner decides about the pair

The step above follows the budgets' pair wherever the budgets have a rule. Four points where the
occupancy might want a rule they do not have, or have the other way; each is written here with what
it would have said of gates b85 to b88 (their `occupancy.json` and frame records, read on 2026-12-08),
and the built form is named.

1. **Whether a pair may turn a quiet over green** (the owner's choice; built: the stricter form).
   [ADR-0085](../adr/0085-a-busy-budget-run-is-judged-by-a-pair.md) decision 2 keeps the budgets'
   quiet over red whatever the pair, because an absolute budget is what a quiet flight is held to, and
   until the owner chooses the gate is no more lenient than it was. **Built**: a quiet over's pair is
   flown (about 13 minutes) and recorded and printed in full as evidence, and the column stays red
   whatever it reads; a `pass` or `paired` there is said as what the pair read, the column red because
   the over was quiet, the merge the owner's, and no chain is lengthened. **The other form**, which the
   row's wording asks for: the occupancy's limits are not an absolute budget (they sit a tenth past
   the slowest of seven flights over three sessions, and one binary read every pass 8 to 19 % slower
   in one session than another, "The limit per pass"), so a quiet over cannot tell a session's state
   from a binary's; under it a quiet over's `pass` or `paired` would turn the column green and its
   `paired` lengthen the flight's chain, and the guard against a drift each pair passes would be the
   chain's end alone. Only b88 was over, so only b88 tells the two apart: the built form keeps it red,
   the merge the owner's as it was; the other form would have flown its pair (not flown on b88's
   binaries), and while the four flights the coordinator flew that hour without the profiler read
   `accumulate`'s first repeat at 1.002, 0.987, 0.996 and 0.978 ms, under the 1.034 limit (`pass`),
   the proof's four judged flights under the profiler in the same state (below) read 1.036 to 1.078
   with issue under its limit, which is `busy` and keeps the red too. b85 to b87 were within their
   limits and fly no pair under either form. The switch is one line, the red guard in
   `Resolve-OccupancyPairState`, with the wording of `Get-OccupancyPairHeld` and
   `Get-OccupancyRedWhy`; taking the other form would also want an ADR beside ADR-0085's decision 2.
2. **A pair that cannot settle leaves the limit's state** (built). Red stays red, inconclusive stays
   inconclusive: the budgets' unsettled pair is likewise the state the run had without it (and under
   point 1's built form a quiet over is red whatever its pair). The row's
   wording asked for inconclusive when the kept binary cannot stand; that would turn a quiet over with
   no reference from the gate's red into a column that holds nothing, unless the column were given a
   place among the gate's `states`, which it has never had. Either way the merge is the owner's.
3. **The window's mean against the flight's median.** The limits judge the window's mean, which
   R341's slow frames move while the median stands. Over the six gate flights (one not quiet, b86b):

   gate | quiet | `accumulate` mean / median | `gi fold` mean / median | the frame mean / median | mean form | median form, today's limits
   ---|---|---|---|---|---|---
   b85 | yes | 0.769 / 0.765 | 0.101 / 0.149 | 4.068 / 3.878 | green | red: `gi fold`
   b85b | yes | 1.011 / 0.768 | 0.118 / 0.160 | 4.683 / 4.414 | green | red: `gi fold`
   b86 | yes | 0.968 / 0.775 | 0.112 / 0.181 | 4.466 / 3.939 | green | red: `gi fold`
   b86b | no | 0.973 / 0.764 | 0.113 / 0.155 | 4.474 / 4.212 | green | inconclusive: `gi fold`
   b87 | yes | 0.910 / 0.776 | 0.107 / 0.179 | 4.237 / 3.924 | green | red: `gi fold`
   b88 | yes | 1.040 / 0.779 | 0.116 / 0.182 | 4.676 / 4.341 | **red: `accumulate`** | red: `gi fold`

   The mean is the read's (the zone's time in the 8 s window over the window's frames); the median is
   the engine's own timer per frame over the flight's 4,323 records, since the records do not mark
   the window's frames. They are two instruments: on `gi fold` the timer reads 0.04 to 0.07 ms above
   the read on every gate, so **the median form cannot use today's limits** (all six over `gi fold`'s
   0.132), and needs limits taken on its own figure, which moves a limit and is the owner's. On
   `accumulate` alone the median held 0.764 to 0.779 ms over the six (0.015 ms apart) where the mean
   moved 0.769 to 1.040 (0.271), so a median form would have been green at every gate on that pass;
   the median would also stop seeing a regression that slows only some frames. Built: the mean,
   unchanged, and the pair reads it too.

   **What each statistic reads** (R341's measurements, section 15 of
   `docs/experiments/frame-waits-on-the-card.md`, on its branch at this writing). Three things the
   binary does not cause move a gate flight: (a) under the profiler every gate flight carries 1 to 4
   stalls of 11 to 500 ms in one zone (b85: `accumulate` 500 ms; b87: 71 and 252; b82: the resolve 279
   and 317), where no flight without the profiler has a zone over 10 ms, and one 500 ms frame alone
   adds 0.116 ms to the window's mean; (b) two runs of slow frames come at a fixed time after the
   process's first frame (4 to 5 s and 6 to 7.5 s), inside the window after a 2 s warm-up and outside
   it after 8 s; (c) a state of single slow frames, a 97.9 Hz beat that is not the frame's, adds about
   0.1 ms to `accumulate`'s mean in a flight that is in it. b88's `accumulate` mean of 0.930 over its
   median of 0.779 (both the engine's timer over all 4,323 records, not the window's 1.040) is +0.050 from the runs and +0.103 from the single frames. **The mean** reads all
   three, so its limit is crossed by the profiler's stalls and the beat as readily as by the binary;
   **the median** reads none of them, and none of a regression confined to a minority of frames;
   **the pair** reads all three on both sides, so the stalls and the runs largely cancel and the beat
   cancels only when both sides are in the same state, which the pair's spread then shows. Four
   options for the owner, none built and no limit moved: (i) the mean, as now; (ii) the median, with
   limits taken on its own figure; (iii) **the window starting after both runs** (past 7.5 s from the
   first frame), which keeps the mean and drops (b); (iv) **a rule for a frame whose zone passes 10 ms
   under the profiler** (left out of the window, or counted and named), which drops (a). (iii) and
   (iv) are R342's, beside the mean and the median; any of them changes what the pair reads too.
4. **A share has no pair floor.** A share line over in both tip flights is `unpaired`, so a pair
   cannot settle an over that carries one (b88's carried two: issue 39 % under 41, warps 41 % under
   42). A floor from the within-session spread ("Within one session the floor is narrow": three
   points in issue and warps over three quiet flights) would be a new tolerance, the owner's.

The budgets' watts are a recorded column too (T259): `budgets.board_power` carries each run's
`BoardPower` block from the flight's `report.json` (the end flight's for the runs flown again),
absent with its reason while `tools/frame-budget.ps1` samples only with `ENGINE_BOARD_POWER=1`.

**The forest is not a gate scene: the coordinator reads it after each merge** with the same tool and
keeps its table beside the gate's. From a PowerShell 7 prompt (an array argument survives `&`, not
`pwsh -File`), with the merged `engine-view` copied out, `$st` the staging's folder
(`$env:ENGINE_LOCAL_ROOT/staging/v41` today) and its three roots named, and the forest's own arguments (`--no-lights` as its launchers run it), the standing pose held 150 s:

```powershell
& tools/gpu-pass-metrics.ps1 record -Exe <bin-gated>/engine-view.exe -Out <dir>/S1 -CameraPath <standing-150s.json> -Delay 200 -Duration 30 -EngineArgs @('--scene', "$st/scene-staging.json", '--ddc', "$st/ddc", '--materials', "$st/materials-b69", '--width', '3840', '--height', '2160', '--raster', 'rt', '--shadows', 'rt', '--tunable', 'renderer.shadow.micromaps=true', '--tunable', 'renderer.gi.mode=bounce', '--tunable', 'renderer.gi.guide=true', '--tunable', 'renderer.gi.memory=true', '--tunable', 'renderer.reconstruction.accumulation=on', '--tunable', 'renderer.flora.motion=true', '--tunable', 'renderer.flora.wind_strength=0.7', '--tunable', 'renderer.wind.speed_m_s=3', '--no-lights', '--time-of-day', '15', '--world-rate', '1', '--lod', '1', '--deform-pool-mib', '64', '--rt-budget-mib', '0', '--time-rate', '0', '--terrain-tiles', '--terrain-far', '6', '--terrain-async', '--memory-report', '--repeat', '1')
& tools/gpu-pass-metrics.ps1 read -Out <dir>/S1 -DropRaw -ZonesJson <dir>/S1/occupancy.json *> <dir>/S1/read.txt
```

The walk is the same two with the grounded walk's path and `-Delay 125 -Duration 30`: the load is
about 105 s and the walk 80, so a later start captures nothing and exits 5. What the last one cost
(batch 81's read, 2026-12-01): a capture's flight about four minutes under the lock (the load, the
delay and the window), about 470 MB of report and export for 30 s at 2 kHz, and about eight minutes
to read; read the free physical memory first (24 GB, which the tool's own quiet check refuses
under) and the card's (22 GB). `-DropRaw` deletes the report, the export and the database once the
read has its table, whatever the read did; keep `read.txt`, `occupancy.json`, `frames.jsonl` and
`power.json`.
