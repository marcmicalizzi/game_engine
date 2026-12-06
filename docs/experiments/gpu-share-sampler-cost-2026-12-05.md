# What sampling the card's other users costs a budget flight (T230, 2026-12-05)

`tools/frame-budget.ps1 -GpuShare` reads other programs' share of the GPU at every look of a pinned
flight ([bench](../subsystems/bench.md#frame-budgets), "Other programs' share of the GPU through a
flight"), off by default because the budgets were taken without it and nothing had measured what a
look costs the flight it reads. Roadmap T230 wants the gate to record the share on every budget
flight, as a column that decides nothing, so that a threshold can later be set from gates' own
flights; that is worth doing only if the sampling leaves the budgeted lines where they were. This
page is the pairs that asked, and the answer: **not shown free**.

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

## What moved

**Two rows moved by more than the pair's own spread, read as what the flights without the sampler
varied by among themselves.**

- **The light run's frame thread.** Its median read 0.464, 0.724 and 0.670 ms sampled against
  0.479, 0.455 and 0.429 without, and two of the three sampled flights read `busy` over the run's
  `cpu_ms` limit where no unsampled flight did. In those two the frame thread's fast mode itself sat
  at 0.718 and 0.665 ms against 0.422 to 0.473 in the run's other four flights, every frame about 1.5
  times dearer with the slow share no higher (3.8 and 2.4 %): the shape a busy sibling of the pinned
  frame CPU gives ([bench](../subsystems/bench.md#frame-budgets), "The frame thread pinned": a loop
  on that core's other hyperthread made every frame 1.4 times slower). A look is WMI work in the
  tool's own process and in the WMI provider's host, on any core, that sibling included. **It is not
  shown to be the look**: others' CPU read 94 % at the end of both slow flights and 19 to 39 % at the
  end of the other four, so the machine changed under that pair, and three pairs do not separate the
  two causes. The first sampled flight, with others' CPU at 37 to 39 %, read 0.464.
- **The desert's total p99**, higher sampled in each pair (+0.049, +0.066, +0.013 ms), its mean
  difference past the unsampled flights' range and inside the sampled ones'. The desert's resolve
  p99 was higher sampled in each pair too (+0.090, +0.224, +0.072), inside both ranges. Three pairs
  all higher is what chance alone gives one time in eight.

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
frames no look could have touched: nothing here ties a slow GPU frame to a look. A Rayleigh test of
the slow frames' phases over periods of 2.4 to 3.2 s found no peak at the looks' period in any
flight, sampled or not.

## What the share itself read

A mean of 1.0 to 1.5 % in every sampled flight; 11 to 18 of each flight's 71 to 101 looks above zero;
the busiest look 11 % in every one, and always among its first 13 looks, which fall in the load. The
counter (`UtilizationPercentage`) is a whole percent. On the desert the looks came every 2.6 to 2.8 s, and the
frame thread's pin was looked at in the same loop, so a sampled flight's pin read 71 to 102 looks
against 90 to 146 unsampled; every pin held. The board drew 104 to 138 W a flight on the desert and
65 to 68 W on the light run, the same on both sides.

## What follows

The switch stays off and the gate does not pass it. Before it may: a look that keeps off the pinned
frame CPU's core, which the tool can arrange for its own process but not for the WMI provider's
host, so most likely the counters read in-process through one query left open for the flight
instead of a WMI enumeration of about 1,150 engine instances a look; or fewer looks. Then the pairs
again, on the light run first, where the frame thread is judged and the cost showed, and with each
pair's two flights close enough in time that others' CPU reads alike at their ends.
