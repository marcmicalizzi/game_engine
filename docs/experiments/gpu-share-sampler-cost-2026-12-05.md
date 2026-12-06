# What sampling the card's other users costs a budget flight (T230, 2026-12-05 to 06)

`tools/frame-budget.ps1 -GpuShare` reads other programs' share of the GPU at every look of a pinned
flight ([bench](../subsystems/bench.md#frame-budgets), "Other programs' share of the GPU through a
flight"), off by default because the budgets were taken without it and nothing had measured what a
look costs the flight it reads. Roadmap T230 wants the gate to record the share on every budget
flight, as a column that decides nothing, so that a threshold can later be set from gates' own
flights; that is worth doing only if the sampling leaves the budgeted lines where they were. This
page is the pairs that asked, and the answer: **not shown free, and not sized**. It rests on one row, the
desert's total p99, at the strength of three pairs that agree in sign; the light run's frame thread
moved further, but the records lay that row to the machine and not to the look (below).

## How it was flown

- One tree's `msvc-release` `engine-view` at b224cabe2, flown by `tools/frame-budget.ps1 -Run <id>
  -WaitQuiet 20` with `-GpuShare` (S) against without (P), each flight a process of its own under a
  GPU lock of its own (waits for the lock of up to 489 s), two minutes between flights.
- Two budget runs: `endless-surround3-rt` (the desert at three screens with traced shadows, a heavy
  GPU frame of about 4.3 ms, the run whose chain p99s have turned gates red by day) and
  `endless-1080p-csm` (the same desert at 1080p with the cascaded maps, a frame of about 1 ms, where
  the frame thread's `cpu_ms` is judged closest to its time).
- Each run: one unjudged warm-up flight, then three pairs in the order S P, P S, S P.
- The card's watts sampled on both sides (`ENGINE_BOARD_POWER=1`), so the one sampler the gate does
  not run is on both sides alike.
- The machine: the Windows session locked throughout (every flight compared with the `locked`
  budgets), other rows' builds and tests on it, others' CPU 19 to 100 % at the flights' ends. No
  flight was quiet, so every figure is an upper bound, and what a pair says is a difference between
  two upper bounds taken minutes apart.

## The pairs

Each side's three flights and their mean, every figure in milliseconds:

| run | line | S1 | S2 | S3 | P1 | P2 | P3 | S − P | range S | range P |
|---|---|---|---|---|---|---|---|---|---|---|
| `endless-surround3-rt` | GPU `total` median | 4.292 | 4.300 | 4.273 | 4.290 | 4.264 | 4.264 | +0.016 | 0.027 | 0.026 |
| | GPU `total` p99 | 6.301 | 6.326 | 6.237 | 6.252 | 6.259 | 6.224 | **+0.043** | 0.089 | 0.035 |
| | GPU `resolve` p99 | 3.791 | 3.833 | 3.596 | 3.701 | 3.609 | 3.524 | +0.128 | 0.236 | 0.176 |
| | GPU `rt` p99 | 1.661 | 1.689 | 1.692 | 1.654 | 1.671 | 1.772 | −0.018 | 0.031 | 0.118 |
| | GPU `clas` p99 | 0.565 | 1.220 | 0.579 | 0.565 | 0.763 | 0.579 | +0.152 | 0.655 | 0.198 |
| | `cpu_ms` median | 0.995 | 1.005 | 0.765 | 1.002 | 0.966 | 0.672 | +0.041 | 0.240 | 0.330 |
| | `cpu_ms` p99 | 1.575 | 1.385 | 1.250 | 1.367 | 1.361 | 1.135 | +0.116 | 0.325 | 0.232 |
| `endless-1080p-csm` | GPU `total` median | 0.971 | 0.994 | 0.968 | 0.974 | 0.970 | 0.961 | +0.009 | 0.026 | 0.013 |
| | GPU `total` p99 | 1.632 | 1.681 | 1.633 | 1.640 | 1.654 | 1.618 | +0.011 | 0.049 | 0.036 |
| | `cpu_ms` median | 0.464 | 0.724 | 0.670 | 0.479 | 0.455 | 0.429 | **+0.165** | 0.261 | 0.050 |
| | `cpu_ms` p99 | 0.873 | 1.048 | 0.926 | 0.914 | 0.911 | 0.860 | +0.054 | 0.175 | 0.054 |

Pairs in flight order: S1 with P1, S2 with P2 (P flown first), S3 with P3. Every other budgeted GPU
line of the two runs (`blas`, `clas` at the median, `cull`, `deform`, `hiz`, `hw`, `resolve` at the
median, `rt` at the median, `shadow`, `sky`) moved by 0.003 ms or less at the median and at the p99.
The desert's `clas` p99 is two-moded ([bench](../subsystems/bench.md#frame-budgets), "The desert's
chain p99s are a share of a second mode, not a tail") and says nothing either way.

## The flights, by the clock

Each flight's run started through the row's lock tool at the time given, slept two minutes, then
waited for the machine's GPU lock (the wait given) and flew. Others' CPU at the flight's start and
end and the verdict are the harness's own fields (`machine_state`, the run's verdict); every flight
was `locked` and not quiet.

| flight | run | side | run started | lock wait | others' CPU start / end | verdict | `cpu_ms` median |
|---|---|---|---|---|---|---|---|
| f00 | desert | warm-up | 21:58 | 0 s | 100 / 55 % | busy | 0.975 |
| f01 | desert | S | 22:04 | 0 s | 100 / 100 % | busy | 0.995 |
| f02 | desert | P | 22:11 | 0 s | 100 / 100 % | busy | 1.002 |
| f03 | desert | P | 22:19 | 0 s | 60 / 99 % | busy | 0.966 |
| f04 | desert | S | 22:25 | 2 s | 100 / 86 % | busy | 1.005 |
| f05 | desert | S | 22:33 | 12 s | 44 / 51 % | busy | 0.765 |
| f06 | desert | P | 22:39 | 413 s | 50 / 41 % | busy | 0.672 |
| f07 | light | warm-up | 22:51 | 110 s | 43 / 31 % | pass | 0.484 |
| f08 | light | S | 22:59 | 21 s | 37 / 39 % | pass | 0.464 |
| f09 | light | P | 23:05 | 54 s | 80 / 27 % | pass | 0.479 |
| f10 | light | P | 23:12 | 489 s | 98 / 38 % | pass | 0.455 |
| f11 | light | S | 23:26 | 319 s | 59 / 94 % | busy | 0.724 |
| f12 | light | S | 23:57 | 0 s | 56 / 94 % | busy | 0.670 |
| f13 | light | P | 00:03 | 48 s | 65 / 19 % | pass | 0.429 |

f12's run was asked for at 23:37 and held by the lock tool until 23:57, because others' memory kept
the machine's free physical memory under the tool's 14 GB floor (7.6 GB at 23:49): the busiest
stretch of the evening, and it lands on the light run's two middle sampled flights.

## What moved

**Not shown free, and not sized.** On the desert the total p99 read higher sampled in each of three
pairs: +0.049, +0.066 and +0.013 ms, each the sampled flight's p99 less its pair's (S1 − P1, S2 − P2,
S3 − P3 in the table above), a mean of +0.043 ms (the mean of the three sampled flights less the mean
of the three unsampled), past the unsampled flights' spread of 0.035 and inside the sampled ones' of
0.089. All three one way is what chance alone gives one time in eight (a paired t over the three is
about 2.7 on two degrees of freedom, two-sided p about 0.11), so it says the sampler is not shown free
and says nothing of how much it costs. The desert's resolve p99 was higher sampled in each pair too
(+0.090, +0.224, +0.072), inside both sides' ranges.

**The light run's frame thread is the machine's, not the look's.** It read dearer in the two sampled
flights whose ends found others' CPU at 94 % (0.724 and 0.670 against 0.455 and 0.429 ms), but by
four observations in the records that row is the machine's:

1. The rise is even through each of the two flights: their `cpu_ms` median by tenth of the flight is
   0.645 to 0.775 and 0.615 to 0.709 ms, and only 18 and 25 % of their frames are under 0.55 ms against
   68 to 78 % in the run's other four.
2. A look is about 0.5 s of work in every 2.5 to 3.1 s, a fifth of the flight, and work there a fifth of
   the time cannot make three quarters of the frames dearer; the 1.4 times a busy sibling of the
   pinned frame CPU costs ([bench](../subsystems/bench.md#frame-budgets), "The frame thread pinned") was
   measured with a loop that never stopped.
3. The frame thread carries nothing at the looks' period: the first harmonic of `cpu_ms` at each
   flight's own look period is 0.003 ms in both, against a rise of about 0.2 ms, and the largest in
   2.4 to 3.2 s is 0.006 to 0.012 ms in all six flights, sampled or not.
4. The one sampled flight on a machine like its pair's (f08, others' CPU 37 and 39 %) read 0.464
   against its pair's 0.479: sampled, and cheaper.

**The order's bias.** The order S P, P S, S P puts the second pair's sampled flight beside the third's,
and on the light run both fell in the busiest stretch above. On the desert the order costs little:
fitting a straight drift over the six flights in their order together with the side gives +0.040 ms
for the side against +0.043 raw. Flying a pair's two flights closer together would not have helped:
the light run's third pair flew six minutes apart and read 94 % and 19 % at their ends.

Nothing moved at a GPU median: the largest difference was the desert's total, 0.016 ms, inside both
sides' ranges.

## What the slow GPU frames are not

If a look slowed the card, the slow frames would follow the looks. The desert's slow `resolve`
frames (over 1.25 times the flight's median: 2.2 to 3.7 % of each flight's 7,201) were set against
the looks' times. The looks are timed from the flight's start (`at_s` in `<id>.gpu-share.json`) and
the frames by their GPU start (`gpu_frame.first_ns`), two clocks with an unknown offset, so every
offset from 0 to 150 s by 0.05 s was tried and the largest share of slow frames within 0.5 s after
a look kept. As the null, each unsampled flight's slow frames went through the same search against
its pair's looks:

| pair | sampled: slow frames within 0.5 s after a look | unsampled, against the same looks |
|---|---|---|
| 1 | 66 of 255 (25.9 %) | 79 of 257 (30.7 %) |
| 2 | 76 of 264 (28.8 %) | 61 of 221 (27.6 %) |
| 3 | 56 of 189 (29.6 %) | 43 of 160 (26.9 %) |

Chance alone is 18 to 19 % (half a second of each 2.6 to 2.8 s between looks), and the search over
offsets lifts both columns alike. The sampled flights' slow frames follow the looks no more than
frames no look could have touched: nothing here ties a slow GPU frame to a look. The same slow
frames' phases, tested for any period from 2.4 to 3.2 s (a Rayleigh statistic), peaked at 4.9 to
8.9 in every flight, sampled or not, and in no sampled flight at its looks' period (3.045, 2.480
and 2.530 s against looks every 2.75, 2.75 and 2.61 s).

## What the share itself read

A mean of 1.0 to 1.5 % in every sampled flight; 11 to 18 of each flight's 71 to 101 looks above zero;
the busiest look 11 % in every one, reached 2 to 7 times a flight and well into the path (f12's at
looks 14, 22, 30 and 38, every eighth look, about every 21 s), not only in the load. The counter
(`UtilizationPercentage`) is a whole percent. The looks came every 2.5 to 3.1 s, and the frame
thread's pin was looked at in the same loop, so a sampled flight's pin read 71 to 102 looks against
90 to 146 unsampled; every pin held. The board drew 104 to 138 W a flight on the desert and 65 to 68
W on the light run, the same on both sides.

## What follows

The switch stays off, and the gate's column (every budget flight sampling the share, recorded in
the verdict and deciding nothing) was not built, because its condition, a look shown free, was not
met. What would meet it is not yet a cheaper look: the records do not show the look costing the
frame thread anything, and a cheaper look is worth building only if the next pairs show a cost. The
next step is the pairs flown again with others' CPU sampled through both flights of every pair (the
pinned frame CPU's hyperthread sibling above all, beside the whole machine), in an order that never
puts two flights of one side together (for example S P P S P S S P), on the desert, where the one row
that stands moved. The record itself is for the threshold: once gates' own flights carry the share
beside their p99s on a busy day, the share that calls a flight busy is set from them. **Until then a
red stays red**, read as before, by hand against the previous gated binary.