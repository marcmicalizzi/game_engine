# The bounce's cache read: the cell without a 64-bit division, tried and not merged (R294)

Roadmap [R294](../roadmap.md); the occupancy track. The world-space cache and its read are
[renderer](../subsystems/renderer.md#indirect-light-the-world-space-cache)'s; the stages that built
the read are [the cache's page](gi-cache-2026-11-07.md); the forest's frame by pass, which this
row's figures stand beside, is [frame waits](frame-waits-on-the-card.md#the-forest-by-pass).

**In short: a null result, and the change was not merged.**

- **The question.** The resolve's read of the bounce's cache found a point's cell by three
  **signed 64-bit floor divisions a level** (`terrain_floor_div(shifted, 25 << l)` in
  `gi_read_level`, and the same in the sample pass's `gi_cell_hash`), a division the card has no
  instruction for, run up to 24 times a pixel. Was that what the read waits on?
- **What was tried** (batch 82, 2026-12-01, on a branch of its own): the cell as the level's
  arithmetic shift followed by a floor division by **the constant 25**, the floor below zero
  written out on the magnitude, in one function every writer and reader of the cache called. The
  function is given as text [below](#the-function-that-was-tried), so the trial can be made again
  without the branch.
- **Exact.** The two forms gave the same cell, bit for bit on the card and against a CPU mirror,
  for **66,045 coordinates at each of nine levels**, on both test tiers.
- **What the forest measured.** Standing, the resolve was **0.04 to 0.09 ms dearer in all three
  interleaved pairs** (9.09 against 9.15 ms at the mean, 0.7 %); walking, no difference outside
  the walk's own spread; the board's watts the same. Every figure is an upper bound: the machine
  was shared (others' processes at 21 to 75 % of the CPU at the pairs' starts and ends), and some
  flights were started under the staging's memory line.
- **What the driver said.** The forest's resolve pipeline held 168 registers a thread on both
  sides; its local memory was 720 bytes on the base and 704 with the change; its binary 0.8 %
  larger.
- **The verdict: the 64-bit divisions are not what the resolve waits on.** The change was **not
  merged**, because it measured 0.7 % slower standing and changed nothing walking. The tree keeps
  `terrain_floor_div` in the cache's read and its sample pass, as before; nothing in the tree
  calls the function below.
- **The probes.** What the read does wait on, by the read's own rules, is its probes: 8 to 64 a
  pixel through a hash, two dependent reads each, a level waiting on the one before it. That is
  **an estimate from the read's rules, not a count**: nothing reads the cache's state back.
  The one exact lever costed here is a quad's four pixels sharing a level's probes where they
  fall in the same cells (R299: built, measured to cost on the grove and the forest, and taken
  out by R312, [below](#r299-a-levels-probes-shared-across-a-quad)); the others change the picture.

## Why the read was looked at

R219's first stage put about two thirds of the bounce's cost in the resolve's read of the cache,
and the forest by pass of 2026-12-01 has the resolve at 10.2 to 10.4 ms of an 18.8 ms standing
frame, issuing on 15 % of cycles with a fifth of the warp slots held. An outside reading of
2026-12-01 pointed at two things in the read, both confirmed by reading `gi_cache.slang`:

- `gi_read_level` finds a point's cell by three **signed 64-bit floor divisions** a level, by a
  cell size of 25 mm shifted by the level (`terrain_floor_div(shifted, 25 << l)`). The card has no
  64-bit integer division: a division by a value the compiler cannot see is a subroutine of a few
  dozen instructions, and the read runs it up to 24 times a pixel (three axes, up to four levels,
  up to two faces).
- Each level then **probes up to eight corners through a hash**: three 64-bit mixes, a read of the
  bucket's eight keys, and on a hit the cell's words, each read waiting on the one before it.

The row tried the first, because it is exact and small; the second is costed below and is R299.

## The cell without a 64-bit division

floor(x / (a·b)) is floor(floor(x / a) / b) for every signed integer x and positive integers a and
b, and an arithmetic shift right by l is floor(x / 2^l) for a negative x too. A cell at level l is
25·2^l mm wide, so the cell index is the level's shift followed by a floor division by **the
constant 25**, which the compiler turns into a multiply-high and a shift.

### The function that was tried

In `gi_cache.slang`, beside `gi_cell_mm`:

```slang
// floor(mm / (25 << level)), as the level's shift and then a floor division by the constant 25.
int64_t gi_cell_index(int64_t mm, uint level) {
  const int64_t s = mm >> level;
  if (s >= 0) return int64_t(uint64_t(s) / 25ull);
  return -int64_t(uint64_t(-(s + 1)) / 25ull) - 1;
}

int64_t3 gi_cell_of(int64_t3 mm, uint level) {
  return int64_t3(gi_cell_index(mm.x, level), gi_cell_index(mm.y, level),
                  gi_cell_index(mm.z, level));
}
```

The negative branch is the floor written out on the magnitude, −⌊(−(s+1))/25⌋ − 1 for s < 0,
which never overflows (`INT64_MIN` included), rather than left to the division's rounding towards
zero; the unsigned division also keeps clear of the signed `%` and `/` of a negative i64 that
[the native terrain materials](native-terrain-materials.md) found unreliable on this compiler and
device. The trial called it from both sides of the cache, so a key the sample pass writes could
not differ from the one the read looks for:

- the read: in `gi_read_level`, `base = gi_cell_of(shifted, l)` in place of the three
  `terrain_floor_div(shifted.*, size)` (the point still shifted half a cell back first);
- the keys: in `gi_update.slang`'s `gi_cell_hash`, which every insert, young test and guide lookup
  goes through, `gi_cell_of(gi_point_mm(params->eye, s.position), l)` in place of the three
  divisions by `gi_cell_mm(l)`;
- a CPU mirror operation for operation (`gfx::gi_cell_index` in `gi_cache.h`), which replaced the
  CPU helper `gi_floor_div` that only tests called.

### How the two forms were held equal

A device case (`gi cell: the shift and the constant 25 find the variable division's cell`, in a
test file and a probe shader of the trial's branch) ran both forms on the card, one coordinate a
thread, at every one of the nine levels: 44,000 random values (40,000 over the world's range,
±2^31 cells of 64 m, and 4,000 over all of an i64), every multiple of each level's cell from −200
to 200 with one less and one more, the read's half-cell-shifted points the same way, the world's
edge on both sides, zero, and the two ends of an i64 — **66,045 coordinates**. It held the new form
to the old bit for bit, the old to a CPU floor computed by the truncating division and its
correction, and the CPU mirror to the card's new form. It passed on the RTX 5090 and again on the
baseline tier (`ENGINE_GFX_TEST_DEVICE=titanxp`), 26 of 26 cases each, the cache's key cases with
it. **Taken out, it failed**: with the floor's correction removed (the negative branch truncating,
as a plain division would) the case read `forms differ at -1 level 0: 0 against -1`, and two of
the cache's key cases failed (a point moved by whole world cells landed one cell short).

### What the compiled code said

The case also compiled one point's three cells a thread by each form alone and read the driver's
statistics (`ENGINE_PIPELINE_STATISTICS=1`):

| form | registers | binary, bytes |
|---|---:|---:|
| a divisor the compiler cannot see | 24 | 2,048 |
| the old form, `25 << l` with `l` from the input | 24 | 2,176 |
| the tried form, the shift and the constant 25 | 22 | 2,176 |
| the constant division written out as a 64 × 64 multiply-high in 32-bit limbs | 18 | 2,560 |

(Registers from the case's run log; the first row and the binary sizes are the author's log, not
checked against a record here.) **The statistics do not part the forms.** The binary's size is the
code laid down, not the instructions a thread runs: a division by a variable is a subroutine laid
down once and run every call, a division by a constant a multiply-high laid down inline at each
axis. The driver offers no instruction count, so the forest's pair below was the measure.

In the trial's build the sixteen large resolve modules and the sample pass's two changed SPIR-V,
0.1 to 0.9 % larger each (the floor's two branches inlined at every call), with no compile peak
higher than the base's beyond 32 MB and the largest 2,436 MB, under `build.shader_pool`'s
4,096 MB (the author's build records, not checked here).

## Every 64-bit division and modulo the frame's shaders run

`git grep` under `domain/gfx/shaders` (where every shader of the frame lives; `systems/renderer`
has none) for a `/` or `%` on a 64-bit operand, comments not counted, at `15617adb1`. This is the
tree as it stands: the cache's two rows are still divisions by a variable.

| where | what divides what | how often | by a constant? | what R294 found |
|---|---|---|---|---|
| `gi_cache.slang` `gi_read_level` | a point's mm by the cell, `25 << l`, three axes | a level a face: 3 to 24 a pixel of the bounce's read, and again in every hit the sample pass shades (`hit_shade.slang`'s `scene_ambient`) | no | tried as the constant form; no faster on the forest; not merged |
| `gi_update.slang` `gi_cell_hash` | the same, at the surface's level | each sample: its ladder (four levels), the young test, the guide's cell; each direction round the eye | no | the same |
| `scene.slang` `terrain_lattice_index` (`terrain_floor_div`) | a terrain tile's corner mm by the lattice spacing | two a vertex of the deform pool's terrain stage (`deform.slang`) | no | the corner's quotient is the tile's, the same for every vertex of it, so it could be found once a tile; not proposed (below) |
| `terrain_material.slang` `terrain_mask_axis` | the point's mm by the mask's spacing, then the mask cell by the tile's cells | four a ground pixel a mask sample (two axes, two divisions) | no | not proposed (below) |
| `terrain_material.slang` `terrain_hex` | `97·cell·64000 − 56·cell·64000` and `112·cell·64000` by `28·pitch` | two a stochastic layer's projection a ground pixel | no | both dividends are the frame eye's cell, the same for every pixel of the frame |
| `terrain_material.slang` `terrain_phase` | `|cell·64000|` modulo the layer's pitch | three a tiled or stochastic layer a ground pixel (`terrain_phase3`) | no | the dividend is the frame eye's cell |
| `terrain_material.slang` `terrain_glint_axis` | the point's mm by the glint's cell | two a ground pixel with glints | no | not proposed (below) |
| `terrain_material.slang` the map's UV, twice | the eye's offset from the map's corner by 1024 | only past 16.7 km from the map's corner | yes (a shift) | nothing to do |
| `formation.slang` `formation_floor_div` | a distance along a direction by the period | a banded pixel, but in 32 bits within 2,147 km (T94); the 64-bit path is beyond it | no, beyond 2,147 km only | nothing to do |

**What the ground could do, and why it is not proposed as a row.** Three of the ground's divisions
divide a number that is the same for every pixel of the frame — the frame eye's cell times 64,000 —
by a layer's pitch, which is the same for every pixel of a layer. Their quotients and remainders
could be a table a frame (a layer's phase origin and hex origin by projection, the mask's cell
origin), found on the CPU in integers or in a one-thread pass, and read by the resolve in place of
the division; what a pixel then divides is its own offset from the eye, a float the size of the
view and not of the world, as `terrain_uv_offset` and ADR-0053 do it. It would change no picture if
the table held the same integers. But the cache's own divisions, up to 24 a pixel, measured as not
what the resolve waits on, so the ground's, a few a ground pixel, are not likely to be either; this
is written down for a day a capture shows the ground's arithmetic on the critical path.

## The probes a pixel makes

**An estimate, from the read's own rules and the forest's settings; not a count** (R299 later
counted sums a frame, and [R224's section](#r224-a-pixels-read-counted) has the instrument that
counts it pixel by pixel). A count needs
the forest's cache as the frame holds it, and nothing reads the cache's cells back: the header's
sixteen words are all taken (`gfx::k_gi_stat_*`), the frame record carries none of them, and a
counting pass of the resolve's own would be the sixteen large modules built again for a
measurement. So the figures below are what the code does in each state a pixel can be in, with
the share of the forest's pixels in each named where it is known and said to be unknown where it
is not.

**What one probe is.** `gi_hash` (three `gi_mix`, six 64-bit multiplies and their shifts, about 40
instructions), then `gi_find`: the bucket's eight keys, one 32-byte block in two 16-byte loads,
which waits on the hash; on a match `gi_mean`, the cell's last 8 bytes, which waits on the key
read. Two dependent reads a hit, one a miss, and the hash before them. A level's eight corners do
not depend on each other, so they can be in flight together; **a level depends on the one before
it** (the walk decides from what a level took whether to read the next), so a face's levels are
in series, and the two faces of a blended normal are independent of each other. The two waits a
level that the table below counts are therefore what the read **could** be: the loop as written asks
for a corner's cell before it asks for the next corner's keys, up to sixteen in a row, and whether
the driver overlaps them is [R430's question](#r430-a-levels-corners-read-together).

**What a pixel reads** at the owner's settings (the read on, `face_blend` on, `reveal` on,
`spread` off, `confident` 255, the ladder of four):

| the pixel | faces | levels | probes | reads in series (memory round trips) | 64-bit divisions by a variable |
|---|---:|---:|---:|---:|---:|
| ground or wall, its own cells whole (every corner at 255 samples) | 1 | 1 | 8 | 2 | 3 |
| the same near a face's edge | 2 | 1 + 1 | 16 | 2 | 6 |
| its own level not whole, the next one whole | 1 | 2 | 16 | 4 | 6 |
| young: the walk to the ladder's top | 1 | 4 | 32 | 8 | 12 |
| young near a face's edge | 2 | 4 + 4 | 64 | 8 | 24 |
| foliage with a crown prior (one face, two levels from two up) | 1 | 1 to 2 | 8 to 16 | 2 to 4 | 3 to 6 |

(A corner whose trilinear weight is zero is skipped, which happens where the point lies exactly on
a cell's centre plane: one coordinate in 25 · 2^l, a few in a hundred pixels at the finest level,
none to speak of above it.)

Where the forest's pixels stand. **A normal is near a face's edge** (the second component over 0.6
of the largest, the blend's threshold) for about half of directions uniform on the sphere and about
a third of horizontal ones (a trunk's) — 49 % and 31 % by the author's draw of 200,000 normals, not
checked here; the ground's are nearly all one face. **Whether a pixel's own level is whole** is the
cache's state, which the frame does not report; R69 stage 5 found the crowns' cells never reach
255 samples and walk two to four levels, and the ground's and the near trees' converge within the
turn's first frames. So on the forest a pixel makes **8 to 16 probes where the cache is converged
and up to 32 to 64 where it is not**, two to eight memory round trips deep, and 3 to 24 64-bit
divisions by a variable on the way. The resolve's warps spend most of their time not issuing
(15 %), which is what a chain of dependent reads looks like; the pair below says the divisions'
arithmetic is not where the time goes, which leaves the probes' round trips as the likelier cost.

## The forest, base against the trial

The forest staging at the owner's settings (3840 × 2160, `--raster rt --shadows rt`, the bounce with
the guide and the memory, accumulation on, micromaps on, `--no-lights` as the forest's launchers
run, the clock held). The base: the copied-out binaries of main (`07fad734`, main's code at
`15617adb1`). The trial: its branch's release binary, copied out. Both given the staging's `--ddc`
and `--materials`. Standing: the standing pose held 75 s (4,501 frames measured). Walking: the
grounded walk, 80 s (2,401 frames). Three pairs each, interleaved base then trial, one GPU lock a
flight; the trial's first two loads (its cold compiles, one with the driver's statistics) were
flown first and are in no pair. Milliseconds are the medians of the flight's reconstructed GPU
buckets (`resolve`, `gi_trace` — the sample pass — and `total`, the frame's GPU span); watts are
the board's median from `nvidia-smi` (500 ms samples, its own instrument and not the owner's meter)
over the flight's measured window.

**The machine's state; every figure is an upper bound.** The machine was shared all night: others'
processes held 21 to 75 % of the CPU at the pair flights' starts and ends (each flight's recorded
`machine_state`), other rows flew the card between ours, and another session's Linux VM held about
14 GB. The staging asks for 24 GB of free physical memory before a load; when it stood at 19 to
20 GB for eight looks, the flights from the trial's first standing flight on were started at the
general 14 GB line instead (the author's log; the free memory at each start is not in the flights'
records).

| standing | resolve ms | `gi_trace` ms | frame GPU ms | board W |
|---|---|---|---|---|
| base, three flights | 9.097, 9.072, 9.111 | 0.971, 0.970, 0.970 | 16.304, 16.282, 16.312 | 418.9, 416.3, 418.1 |
| trial, three flights | 9.154, 9.160, 9.148 | 0.976, 0.976, 0.976 | 16.380, 16.379, 16.354 | 416.6, 417.0, 416.5 |
| trial − base, by pair | +0.057, +0.088, +0.037 | +0.005, +0.006, +0.006 | +0.076, +0.097, +0.042 | −2.3, +0.7, −1.5 |

| walking | resolve ms | `gi_trace` ms | frame GPU ms | board W |
|---|---|---|---|---|
| base, three flights | 7.374, 7.346, 7.355 | 1.542, 1.491, 1.541 | 19.853, 19.816, 19.897 | 395.4, 395.7, 396.4 |
| trial, three flights | 7.393, 7.556, 7.414 | 1.562, 1.277, 1.265 | 19.870, 19.810, 19.733 | 393.8, 396.4, 399.9 |
| trial − base, by pair | +0.019, +0.210, +0.059 | +0.020, −0.214, −0.276 | +0.017, −0.006, −0.164 | −1.6, +0.7, +3.5 |

**What it says.** Standing, where a flight repeats itself to a few hundredths, **the trial's
resolve was 0.04 to 0.09 ms dearer in all three pairs** (+0.06 at the mean, 0.7 %), the sample
pass 0.005 dearer, the frame 0.04 to 0.10, and the watts the same within the board's own scatter.
Walking, the walk's own spread between flights of one binary (the sample pass 1.49 to 1.54 ms on
the base, 1.27 to 1.56 on the trial; the primary rays 2.98 or 3.08 on either) is larger than
anything the change could move, and the pairs say no more than that the frame is the same within
it. **So the 64-bit divisions were not where the read's time goes**, and the form that removes them
is not cheaper on this card. The driver may also have done part of the old form's work already: a
division by `25 << l` is a division by a value whose shape it can see, and the case's statistics
could not part the two.

**What the driver made of it** (`ENGINE_PIPELINE_STATISTICS=1`, one standing load of each binary
on the forest with the driver compiling under the flag, read from those flights' records): the
forest's resolve pipeline (`visibility_resolve_rt_water_terrain_stochastic`, `fs_resolve`) held
**168 registers a thread on both** (the twelve-warp cap R283 read), **local memory 720 bytes a
thread on the base and 704 with the trial**, and a binary of 5,713,152 bytes against 5,759,104
(+0.8 %); the sample pass (`gi_sample_main`, the terrain module) 96 registers and 128 bytes of
local memory on both, its binary 648,064 against 653,696. So the trial spilled no more than the
base (16 bytes less), and its 0.06 ms is not a spill: the larger binary is the one thing the
statistics show moving, and whether the inlined floor's code is what cost it, or where the driver
laid the rest, they cannot say.

**Not flown**: a labelled Nsight capture a side (the resolve's issue and slots). With the pairs
0.04 to 0.09 ms apart, a capture that costs the flight up to 2 % of its frame (0.3 ms here) cannot
part them, and the night's lock queue (five rows on the forest) gave the time to the pairs.

**Why it was not merged.** A change to the cache's key function is a change to every writer and
reader of the cache and to the sixteen largest shader modules; it is worth that only for a
measured saving. It measured 0.7 % slower standing and nothing walking, so the tree keeps the
division by a variable, and this page keeps the function, the case's design and the figures for
whoever asks the question again (on another card, or with the probes reduced so the arithmetic
is more of what is left).

## What removes probes, costed

Three ways to make fewer probes, each costed with the estimate above. None is built: none is
exact as the cache stands except the second, and it needs a count first.

**1. A level's eight corners in one bucket.** Today each corner hashes to its own bucket, so a
level is eight key blocks. If the bucket were chosen by the cell's coordinates shifted down by one
(an aligned 2 × 2 × 2 block of cells to a bucket of eight slots) and the low bits went into the
key, an aligned block's keys would be one 32-byte read and its cells 256 contiguous bytes. The
eight corners round a point straddle a block's boundary on each axis unless the base is even on
it, so they touch 1, 2, 4 or 8 blocks — (3/2)³ = 3.4 on average — and the key reads a level fall
from 8 to about 3.4 (−58 %) and the cell reads stay 8 but share cache lines. The cost is that a
bucket then holds one block's cells and nothing else: a floor fills four of a block's eight slots
(the layer above it has no cells), so half the slots of the ground's buckets stand empty, where
today a bucket's eight slots take any eight keys that hash to it. That changes which cells live
when the cache is under pressure (the forest's ran full at 32 MiB, R69 stage 4), so **it is not
exact**: the picture moves wherever a bucket fills. Saving at best: 4.6 key reads a level, a
quarter of a converged pixel's dependent reads, on the read and on every insert.

**2. A quad's pixels sharing a level's probes (exact where it applies).** Pixels of a 2 × 2 quad
whose point falls in the same cell at the same level and face read the same eight cells: the same
keys, the same slots, the same means and counts, only the trilinear weights differ. If every lane
of the quad agrees on (base cell, level, face), lane k probes corners 2k and 2k + 1 and the quad
exchanges the four answers (`QuadReadLaneAt`), so each pixel sums the same eight terms in the same
order it does today — **the same bytes** — for a quarter of the probes. The resolve is a fragment
shader, so its quads exist (helper lanes included); a lane that disagrees, or a quad whose lanes do
not all reach the read, takes today's path. What it saves is the quads that agree times three
quarters of their probes, and **how many agree is the count this row could not take** (it needs a
measurement build); a cell at level l is 25 · 2^l mm and the level is chosen so a cell is several
pixels wide, so most quads on the ground should agree and fewer on a crown's edge. The cost is a
quad exchange per corner pair and the agreement test, and the walk's later levels: whether the
quad's lanes agree on the next level too is decided level by level. This is the one worth building
next (row R299: first the count of agreeing quads on the forest, then the read), behind a switch,
held by an ids-and-colour capture equal with it on and off.

**3. A block of pixels reading once (R219's stage 2: the read per 2 × 2 block).** One read at the
block's centre, the four pixels interpolating or taking it whole, a quarter of every probe.
**Not exact**: it moves the read's sample point by up to a pixel's footprint, so it is a shortcut
— one tunable, off, its error stated against the full read on the forest — and the owner judges
it. It saves more than 2 (every quad, agreeing or not) and is the fallback if 2's agreement turns
out low on the forest.

**What none of them touches**: the young walk's length. A pixel whose own level is not whole
reads two to four levels in series whatever the probes cost; on crowns that is R69's stage 5
finding (they never reach 255), and its lever is the walk's (a cap of three levels, the stop at an
eighth), which changes the picture and is the cache's own row.

## R299: a level's probes shared across a quad

**Taken out (R312, batch 87, 2026-12-06).** The share paid on no scene measured: it cost the grove's
resolve 0.36 ms of 3.06 and the forest walk's 0.49 to 0.68 ms of 7.25, in interleaved pairs at both
of `gi sample`'s levels ([the pairs](#the-pairs-batch-86-the-grove-and-the-forest-both-pay-for-the-share)),
because its ballots and shuffles cost more than the probes they returned. So `gi_quad.slang`, the
two `_quad` modules, the hooks in `gi_cache.slang` and `visibility_resolve.slang`, the switch
`renderer.gi.quad_share` and its count `renderer.gi.quad_count`, the CMake option
`ENGINE_GI_QUAD_SHARE`, `gfx::DeviceFeatures::fragment_subgroup_shuffle` and the two cases went,
and the sixteen resolve modules' SPIR-V was the same bytes before and after. This section stays as
the record of what was built and measured; the code it names is no longer in the tree (it is in
the history at `6a94649d9`).

Roadmap [R299](../roadmap.md), the second design [above](#what-removes-probes-costed), built
behind `renderer.gi.quad_share` (off). The code is `domain/gfx/shaders/gi_quad.slang`, reached from
one hook in `gi_cache.slang`'s `gi_read_level` and two at the resolve's call site
(`visibility_resolve.slang`, `fs_resolve`, round `scene_ambient`), all three under
`#ifdef RESOLVE_GI_QUAD`.

### Where the code lives: two modules of its own

**The sixteen resolve modules are the bytes they were.** The share needs the fragment stage's
subgroup ballot and shuffle; compiled into every module, as the first leg (batch 83) wrote it,
every resolve would declare those capabilities and carry the operations whether the switch was on
or not, on a device whose fragment stage may not have them. So the read lives in two modules of
its own, `visibility_resolve_rt_quad` (the test scenes' combination) and
`visibility_resolve_rt_water_terrain_stochastic_quad` (the forest's), each a two-line file that
defines `RESOLVE_GI_QUAD`, includes its base module and then `gi_quad.slang`. The renderer draws
with one (`resolve_quad_module`, `scene_renderer.cpp`) only where `renderer.gi.quad_share` is on
**and** the device's fragment stage has the ballot and shuffle in groups of at least four
(`gfx::DeviceFeatures::fragment_subgroup_shuffle`, read from `VkPhysicalDeviceSubgroupProperties`
at device creation, because Vulkan promises them for compute alone). The flag asks for the basic and
arithmetic operations as well: the `_quad` modules' SPIR-V declares `GroupNonUniformShuffle` and
`GroupNonUniformArithmetic` beside the `GroupNonUniform` and `GroupNonUniformBallot` every resolve
module already declares, and the count's `WaveActiveSum` is what brings the arithmetic in, folded
out of the pipeline with the count off but still a capability of the module. Any other combination, a
device without the capability, the resolve by classes (R151) and the early compile keep their
module and read as before, which is the same picture.

A specialization constant was the other way, and was not taken: the operations would still be in
every module's SPIR-V (the driver folds them out of a pipeline, the module still declares them),
and every module would compile again for it. The cost of the modules is the build's: the forest's
`_quad` module is one more heavy compile (its row in `cmake/shader-costs.txt`), and
`gfx.resolve_modules` is raised from 16 to 18 (`tools/structure-raises/R299.json`). If the pair
pays, the merge question is whether the other six ray-traced combinations get a `_quad` module of
their own or the share moves behind a specialization constant in the eight; if it does not, the two
modules and the file go (row R312).

**Built only on request (batch 86).** The two modules are compiled only in a tree configured with
the CMake option **`ENGINE_GI_QUAD_SHARE`**, off by default (`domain/gfx/CMakeLists.txt`): the
forest's `_quad` module is 3,378 MiB of slangc and about 440 s (`cmake/shader-costs.txt`), which
every build of every preset, the GPU server's included, would otherwise pay each time a file the
resolve includes changes, for a switch that is off. With the option off the renderer embeds
neither module (`scene_renderer.cpp`), `resolve_settings` never sets `gi_quad` and, where the
tunable asks for the share, warns `renderer.gi.quad_share off, the read is each pixel's own` at
load with the reason (not built; with the option on, a fragment stage with no subgroup shuffle;
and `create_pipelines` warns for a scene whose combination has no `_quad` module), so the
pipeline takes the base module by name: the same picture, the same pipeline as
main's. The share's device case is compiled only with the option on; its partner holds the switch
off without it, on every configuration. The define reaches the renderer and its tests alone
(`systems/renderer/CMakeLists.txt`, private to both), so turning the option over recompiles the
renderer and the two modules and nothing else. The structure check counts sixteen resolve
modules again, since it counts the sources an `engine_shaders()` call names and the two are named
through a variable set only under the option. To build them, add `-DENGINE_GI_QUAD_SHARE=ON` to a
preset's configure (`cmake --preset <preset> -DENGINE_GI_QUAD_SHARE=ON` inside Visual Studio's
developer environment on Windows; `tools/dev.ps1` then keeps the value the tree's cache holds). No
preset turns it on.

### The design

**What is shared.** At each level of the walk, a lane finds the level's base cell from its own
point (`terrain_floor_div` of the point shifted half a cell back, three axes), and its eight
corners are that base plus the unit cube. Two lanes with the same base, level and face look up
the same eight keys and read the same cells' words; only their trilinear weights differ. So four
lanes that agree can each look up two corners and hand the four answers round, and every lane
adds the same eight terms, in the same corner order, by the same expressions as `gi_read_level`'s
own loop (`gi_quad_level_add`): the same bits, by construction, wherever the four agree.

**Which four.** A subgroup's lanes 4n to 4n + 3. The read is in deeply divergent code (a pixel
reaches it only if it is not sky, not water and not a diagnostic's early answer, and the walk
decides level by level whether to go on), so a quad operation, which is undefined when its
partner lane is not active, cannot be used blind. Each level's read asks two ballots:

1. `WaveActiveBallot(true)`: are all four lanes of my group at this read? If not, the lane reads
   alone, as before.
2. Each lane compares its base cell (six 32-bit words), level and face with lane 4n's
   (`WaveReadLaneAt`, a shuffle) and `WaveActiveBallot(same)`: do all four agree? If not, alone.

Both answers are ballots the four lanes share, so the four always take the same branch. Each lane
then looks up its two corners, and all sixteen shuffles (the eight cells' last two words, and their
first where the read is measured, `renderer.gi.spread`) run before any lane's own weight decides
whether it keeps a corner. **Exactness rests on the ballots and the agreement, never on lanes 4n
to 4n + 3 being a 2 x 2 quad of pixels**: if the hardware packed its quads otherwise, the share
would only agree less often (the count below says how often it does).

**Helper lanes.** Whether a helper invocation counts as active for a ballot was left open by
Vulkan until `VK_KHR_shader_maximal_reconvergence` (see the
[quad-control proposal](https://docs.vulkan.org/spec/latest/proposals/proposals/VK_KHR_shader_quad_control.html)).
Either answer is safe here: a helper that is active reads real cells for its corners (its loads
run; only its writes are dropped), and one that is not makes its group not whole. The resolve is a
full-screen triangle, so it has helper lanes only where a lane was discarded (the resolve by class,
off by default); the count says how many groups had one.

**Reconvergence.** The shuffles follow the lookups' own branches (a key found or not), and rely on
the four lanes being together again after them. Vulkan promises that only under maximal
reconvergence, which the resolve does not ask for; the case below and the count's bit-for-bit
check (`apart`) are what show it holds on this card's driver.

### The count

`renderer.gi.quad_count` (a measurement, off; it works only with the share on, in a `_quad`
module) sets the specialization constant `gfx::k_spec_gi_quad_count` (299) on the `_quad`
module's resolve pipeline. The resolve then counts, a wave at a time (one atomic add a wave and a
counter), into 64 words **behind the cache's guides** in the cache's own buffer
(`gfx::gi_quad_count_offset`, allocated only with the count on), so `ResolveParams` did not grow:
the address is the cache's, the count and the guide bit are already the resolve's. The resolve's
pass declares the cache as written while the count is on (`declare_gi_read`); two transfer passes
behind it copy the words into the slot's statistics block and clear them
(`add_gi_quad_count_passes`), and the frame that next uses the slot folds them into
`Stats::gi.quad_count` and, with `renderer.gi.log`, a log line `gi quad count` a frame. The words
(`gi_cache.h`, "R299's count"): the lanes at the read's call and the pixels that read a level; the
whole groups of four at the call and those with a helper lane; the probes the lanes would make
alone, their hits and the probes made with the share; a bit-for-bit check of every agreeing read
against the lane's own form (`apart`); for each level, its reads, those in a whole group and those
in an agreeing group; and a pixel's probes, dependent reads (probes and hits) and level reads as
histograms. With the count on the read computes the lane's own form too, to count it, so the count
is never a side of a pair.

### What the count found on the grove (batch 84)

`content/test-scenes/grove`, 1280 x 720, `--raster rt --shadows rt`, the bounce with guides and
memory, accumulation off, 15:00 and the clock stopped, 60 frames, msvc-release on the RTX 5090
(others' builds beside it; the count is a count, not a time). The colour PNG and the visibility
ids are the same bytes with the share off and on.

| word | value |
|---|---|
| lanes at the read / readers | 47 950 / 47 950 |
| whole groups of four / with a helper lane | 11 839 / 0 |
| probes alone / hits / probes made with the share | 396 480 / 218 910 / 346 336 (−12.6 %) |
| level reads at levels 6 and 7 (no other level read) | 29 069 and 20 515 |
| of those in a whole group | 28 694 and 18 218 |
| of those in an agreeing group | 3 268 and 5 092 (11 % and 25 %) |
| pixels by probes made alone, in eights (0, 1–8, 9–16, ...) | 0, 46 333, 1 608, 1, 8 |

Nearly every group of four is whole (helper lanes none, as the full-screen triangle says), but
only 17 % of the level reads agree: four neighbouring pixels share a base cell only where the cell
is large against the pixels' footprint and no edge of a cell falls between them, and level 7
agrees twice as often as level 6. The share removes an eighth of the probes, and a
pixel's dependent chain is one level read for 97 % of the pixels; it cannot be shorter than that,
so the latency the share can take away is that eighth of the probes, not a level of the walk.

**The first build counted 1 716 reads apart, and the picture was still the same bytes.** Its
shared sum computed the eight trilinear weights in an unrolled form, written apart from
`gi_read_level`'s loop, and the two forms differed in the last bit of some weights; on the grove
no such difference survived to an 8-bit pixel. The sum now runs in the loop's own shape (`for`
over the corners, `lerp(1 - f, f, corner)`) and the count reads `apart = 0` and
`cells_apart = 0` (the second says the cells' words the shuffles handed round were the lane's own
in every agreeing read, so the reconvergence the shuffles rely on held on this driver). The
lesson for the next shared read: exact means the same expression, not an equal one.

### What the count found on the forest (batch 84)

The staging (`game_engine_local\staging\v41`) at the owner's settings, 3840 x 2160, traced
primaries and shadows, the bounce with guides and memory, accumulation on, the share and the count
on (`binA`, msvc-release of `b84-R299`), in the forest window on 2026-12-04 with other rows'
flights queued for the GPU and no builds; free physical memory 25.9 and 26.4 GB and the card 24.3 GB
at the two starts, a power file beside each. One standing flight (120 frames behind 60 of warm-up,
the frame below is the last) and one grounded walk (240 frames; three frames, early, middle and
late):

| | standing | walk 103 | walk 213 | walk 323 |
|---|---|---|---|---|
| pixels at the read | 2.70 M | 4.07 M | 4.78 M | 5.25 M |
| whole groups of four (share of the lanes) | 93 % | 99 % | 96 % | 96 % |
| level reads a pixel | 1.34 | 3.59 | 3.63 | 3.23 |
| level reads in an agreeing group | 22.7 % | 39.3 % | 26.9 % | 39.9 % |
| probes alone / made with the share | 28.9 M / 24.0 M | 114.4 M / 80.4 M | 136.2 M / 108.6 M | 133.0 M / 92.9 M |
| probes the share removes | 17.1 % | 29.7 % | 20.3 % | 30.1 % |
| reads apart / cells apart | 0 / 0 | 0 / 0 | 0 / 0 | 0 / 0 |

No group had a helper lane, and in all 301 frames of the walk and 181 of the standing flight no
shared read differed in a bit from the lane's own (`apart` and `cells_apart` summed to zero). The
standing pose reads one level for 79 % of its pixels (2.14 M of 2.70 M), so its chain of dependent
reads is already the shortest the walk allows and the share takes a sixth of the probes. The walk
reads three levels for most of its pixels at frame 103 (2.53 M of 4.07 M) and three or four at the
other two, and 17 to 32 probes for most of them, the finer levels agree half the time (level 2: 46 % at frame 103), and the share
takes 20 to 30 % of the probes. That is the size of the prize R294 could not count: about a fifth
to a third of the read's probes where the walk is, nothing off its levels' chain.

The early compile (`early_pipelines.cpp`, G237's) builds the base module, so with the share on
the load reports `mismatched` and compiles the `_quad` pipeline after the scene is read: a load
cost of the switch, not of a frame, and a question for the merge if the switch is ever on by
default.

Whether the fifth to a third of the probes is a fifth of the read's milliseconds is the pair's to
say (three interleaved standing pairs, share off and on in one binary, a capture a side, watts):
**owed**, for the clock (the window was R304's first and the rows behind it). Owed beside it: the
`_quad` pipelines' register count and local memory against their base modules'
(`ENGINE_PIPELINE_STATISTICS=1`; the shared read keeps sixteen words of exchanged cells and, with
the count on, the lane's own eight corners live across the walk), since a share that costs the
forest's resolve a warp an SM can lose more than its probes return.

### The pairs (batch 86): the grove and the forest both pay for the share

**The forest's pairs, flown at the join.** The floor never held in the row's own window (01:20 to
02:15 on 2026-12-06: 21.9 to 22.3 GB free against the owner's 24), so the coordinator flew the
chain once the rows were gone: 06:42 to 07:02 the same morning, 28 GB free physical, others' CPU 1
to 7 % and the card 0 to 7 % busy at the flights' ends, the author's one msvc-release binary with
the option on, the staging at the owner's settings (3840 x 2160, `--raster rt --shadows rt`, the
bounce with guide and memory), a warm-up flight first, then the walk off and on interleaved three
times, one GPU lock a flight, read from the second walk on (480 frames a flight). The on side's
records name `visibility_resolve_rt_water_terrain_stochastic_quad`, the off side's its base alone.

| | resolve | at gi's low level | at its high level | gi sample, low (share of frames) / high | span − gi sample − gi fold | W |
|---|---|---|---|---|---|---|
| off | 7.249, 7.289, 7.239 | 6.130, 6.741, 6.186 | 7.917, 7.908, 8.045 | 1.631 (50 %) / 2.312, 1.621 (58 %) / 2.265, 1.627 (50 %) / 2.299 | 18.167, 18.737, 17.864 | 387, 386, 391 |
| on | 7.743, 7.852, 7.915 | 6.648, 7.431, 6.766 | 8.716, 8.733, 8.568 | 1.489 (54 %) / 2.043, 1.634 (64 %) / 2.311, 1.630 (55 %) / 2.232 | 18.567, 19.284, 19.297 | 392, 385, 389 |

The share **costs** the walk's resolve 0.60 ms of 7.25 (+8 %; 0.49, 0.56 and 0.68 pair by pair, 0.52
to 0.69 at `gi sample`'s low level and 0.52 to 0.83 at its high), in every pair, and the watts do
not move. Its yardstick was R316's term, the bounce's read at 3.19 ms of the walk's 7.42 ms resolve
([resolve in passes](resolve-in-passes.md#on-the-forest)): the share returns none of it. It pays on
no scene measured, so by R312 the two modules, `gi_quad.slang`, the hooks and the switch go, and
R326 closes with them.

**The grove, where `visibility_resolve_rt_quad` draws.** `content/test-scenes/grove` along its own
camera path (the first 240 frames, three times behind 60 of warm-up), 3840 x 2160, `--raster rt
--shadows rt`, the bounce with guide and memory, accumulation on, 15:00 with the sun stopped, frame
zones on, msvc-release of `b86-R299` with the option on, one binary, off and on interleaved three
times, one GPU lock a flight, 01:44 to 01:46 with no build running (others' CPU 2 to 9 %, the card
0 to 11 % busy at the flights' ends); read from the second repeat on (480 frames a flight), the
resolve's median, and `gi sample` split at its two levels as R323's rule asks:

| | resolve | at gi's low level | at its high level | gi sample, low (share of frames) / high | span − gi sample − gi fold | W |
|---|---|---|---|---|---|---|
| off | 3.065, 3.049, 3.059 | 2.954, 2.901, 2.997 | 3.161, 3.117, 3.171 | 0.787 (40 %) / 0.909, 0.773 (29 %) / 0.889, 0.802 (54 %) / 0.994 | 5.657, 5.629, 5.690 | 416, 420, 418 |
| on | 3.474, 3.419, 3.390 | 3.389, 3.338, 3.221 | 3.577, 3.551, 3.461 | 0.814 (45 %) / 1.064, 0.799 (51 %) / 0.956, 0.774 (29 %) / 0.888 | 6.021, 5.989, 5.911 | 413, 419, 421 |

The share **costs** the grove's resolve 0.36 ms of 3.06 (+12 %; 0.41, 0.37 and 0.33 pair by pair,
0.22 to 0.44 at `gi sample`'s low level and 0.29 to 0.43 at its high; an upper bound, as every
figure on a shared machine), in every pair and at both of `gi sample`'s levels, and the frame's
span outside the bounce's own passes rises by the same 0.33; the watts do not move. The `_quad` pipeline is no larger than its base (below), so the
cost is the share's own instructions: two ballots and six shuffles a level read to learn whether
the four agree, which every whole group pays and only the 17 % of level reads that agree (the
grove's count, batch 84, at 720p) are repaid for, with an eighth of the probes. The colour
the two sides draw is the same bytes (the grove at 1280 x 720, 60 frames, sun stopped: 0 pixels
apart).

**The meadow, where neither module draws.** `content/test-scenes/meadow` as cooked
(`game_engine_local\sward\g237-meadow`, its sward bakes beside it), walked along the after-merge
walker's path with `--terrain-far 0`, otherwise as the grove, 01:34 to 01:37: its combination is
`visibility_resolve_rt_water_terrain`, which has no `_quad` module, so the switch falls back by name
and both sides draw the base module. The resolve read 4.958, 4.888, 4.874 off and 4.880, 4.866,
4.870 on (the on side 0.078, 0.022 and 0.004 ms under the off pair by pair), watts 391 to 402.
`gi sample` read 0.79 to 0.80 ms at its low level in every frame of four flights, but 1.11 ms at its
high level in 81 % of M1-on's frames and 82 % of M2-off's, so two of the three pairs' sides fell
in different modes (R323): marked here, not flown again, since the verdict is the resolve's own
milliseconds, which the level does not move. A pair of identical pipelines 0.00 to 0.08 ms apart
(0.02 between the medians) is the method's floor on this machine tonight.

**The `_quad` pipeline beside its base** (`ENGINE_PIPELINE_STATISTICS=1`, the RTX 5090's driver,
`vs_fullscreen/fs_resolve`): `visibility_resolve_rt_quad` 128 registers, 128 bytes of local memory,
a 454,144-byte binary, against `visibility_resolve_rt`'s 128, 128 and 388,608 (+17 % code); its
cold pipeline compile 18.1 s. The forest's `_quad` pipeline's statistics come with its flights.

**What the option costs a build** (msvc-release with the option on, slangc's own cost files,
others' work beside it): the forest's `_quad` module 2,921 MiB and 394.8 s, against its base
module's 2,087 MiB and 211.9 s in the same build, and `visibility_resolve_rt_quad` 592 MiB and
9.8 s. With the option off, nothing: the sixteen modules' SPIR-V hashes in a tree with it on are
the base's, and the off tree compiles neither `_quad` module.

### The case

`gi cache: the read shared across a quad draws the same ids and bytes` (`gi_cache_tests.cpp`)
draws a closed box with a sphere, a rounded rock on a slab and a stand of nine crowns, with the
read's spreads off and on, three times each: the share off, on, and on with the count. It holds
the second and third to the first's colour bytes and visibility ids, and the count to having
shared (pixels read, level reads agreed, fewer probes made than alone) with nothing apart. On the
RTX 5090 (msvc-debug, batch 84) every picture was 0 steps apart, and the probes made of those
alone were 341 292 of 384 416 and 394 422 of 478 910 on the box, 311 696 of 334 872 and
343 180 of 390 956 on the rock, 232 564 of 244 956 and 239 316 of 254 364 on the stand (spreads
off, then on): the share takes 5 to 18 % of the probes on fixtures built to agree. The case costs
37 s on that card. With `ENGINE_GFX_TEST_DEVICE=titanxp` the device's tier is raster (no ray
query), the bounce is unavailable and the case says so and returns; its partner, `gi cache: the
read is shared across a quad only where the fragment stage can`, holds the switch to the
capability (`fragment_subgroup_shuffle` false, the share off whatever the tunable says) on every
machine, with no device. The case's fixtures select `visibility_resolve_rt_quad` alone (the count
words it holds are written only by a `_quad` module, so a fixture that fell back to a base module
would fail it); the forest's `_quad` module is held only by the forest flights' `apart` and
`cells_apart`, which compare the shared terms with the lane's own in the count's specialization.
And the fixtures draw at even sizes through a full-screen triangle, so no group of the case has a
helper lane: the helper argument above is by reading, not by the case.

**The case fails without the agreement.** With the agreement ballot taken out (every whole group
shares, agreeing or not: `agree = ... || true` in `gi_quad_read_level`), the box drew 26 104 colour
steps apart with the spreads off and 21 385 with them on, the rock 15 699 and 13 517, and the
count read 34 003 and 37 145 reads apart on the box and 32 915 on the rock: `apart == 0` and
`counted[7] == 0` both failed. Put back, the case passed and the two `_quad` modules' SPIR-V was
the hash it was before.

## R224: a pixel's read counted

Roadmap [R224](../roadmap.md), 2026-12-21. **Built, its cases without a device green; not yet drawn
on a card or flown**, so this section holds the instrument and the questions, and no number of its
own.

R299's count went with R299's code (R312), and it gave sums a frame: level reads, probes, the share
that agreed. What is still open is per pixel, on the walk, where the read is the resolve's largest
term (3.19 to 3.32 ms, R316, R319): how many probes find their key, how long the chain of reads one
after another is and for which surfaces, and what a block of four pixels reading once would save.
The held form of R224 is taken up again only if this count leaves it something.

**The instrument.** It is R384's module and word ([the ladder](resolve-build-up-ladder.md#the-layered-ground-by-its-parts)),
with the last code of its field, 7: `renderer.resolve.diagnose` = **1074659328**
(`gfx::k_resolve_diagnose_read_count`). A flight puts the SPIR-V of
`visibility_resolve_rt_terrain_stochastic_parts` in the drawn variant's place with a `--shaders`
manifest, and with that word the walk in `gi_cache.slang` adds up what it does and `fs_resolve`
returns the sums where the pixel's own read ends, before any reflection's hit reads the cache
through the same function. It is a wrong picture by design. A pixel with no surface is black. **The
field is full with this code**: the next measurement of the resolve needs a module or a word of its
own.

**The codes** are one 24-bit word, red its low byte and blue its high one
(`gfx::gi_read_count_of`, `gfx::GiReadCount`):

| bits | what | most the walk can do | cap |
|---|---|---:|---:|
| 0 to 6 | probes: buckets looked up | 64 | 127 |
| 7 to 13 | hits: probes that found their key | 64 | 127 |
| 14 to 16 | levels read one after another on the normal's own face | 4 | 7 |
| 17 to 19 | the same on the second face, where the normal is near a face's edge | 4 | 7 |
| 20 to 23 | levels, of either face, where no probe hit | 8 | 15 |

The faces a pixel reads are one, or two where the second count is not zero. A level with a hit is
two dependent reads and an empty one is one, so **a pixel's reads one after another are twice its
levels less the empty ones** (`GiReadCount::trips`), with the second face's after the first's, as
the program runs them; the two faces do not depend on each other, so the longer face alone is the
floor a rewrite could reach. `static_assert`s hold the walk's limits under every cap, so a pixel at
a cap is a fault in the count, and the reducer prints how many there are.

**What it costs switched off: nothing.** Every line of it is inside `#ifdef TERRAIN_PARTS_OUT`,
which only the measurement module defines, so the text of every module the engine draws is what it
was, and the SPIR-V of every one without water is the same bytes in `msvc-debug` with the count and
before it (the water's moved the same day by R330's constant). The measurement module itself went
from 1,326,744 to 1,334,680 bytes. It is embedded in no engine binary; the renderer's test binary now
carries it beside the graphics module's. No parameter, record or buffer changed.

**What holds it.** `renderer: the bounce's read is counted in the measurement module alone`
(`ground_parts_tests.cpp`, no device) reads the shader sources: every line that names the count is
inside the define, each sum is added to in one place, and the word, the shifts and the caps are the
C++ side's. `gi cache: what a pixel's read does is counted into its codes` (`gi_cache_tests.cpp`, a
device that traces) draws the rock on its slab with the module swapped in, once with every cell
whole at one sample and once with about one sample in the whole cache, and holds the codes to what
the walk must do: one level of eight probes on the floor, a second face on the rock exactly where
its normal is near a face's edge, four levels everywhere in the cold cache. **On a device without
ray queries or cluster acceleration structures that case says so and returns, which CTest shows as a
pass**: on such a card a green suite says nothing of the count.

**How the walk is to be counted.** On the forest at the owner's settings, 3840 x 2160, traced
primaries and shadows, with `renderer.reconstruction.accumulation=off` and `--no-medium` (both would
write over the codes) and the classes off.

- **During the walk, not at a held pose.** A capture held at a pose fills the cache first, and a
  filled cache is the standing case: R299 counted 1.34 level reads a pixel standing and 3.2 to 3.6
  walking. So the walk's path carries markers where the eye passes the three held poses (x 225, 360
  and 495 m) and `--marker-captures` draws those frames of the run with the count, with
  `--capture-channels ids` beside them. The cache is the walk's own there: its samples trace the
  scene and never read the picture. The three held poses are the second column.
- **The forest's drawn variant has water**, and the measurement module refuses it, so the swap
  draws the water's pixels by the plain path. They are left out of the table by the ids. The land
  reads the cache as it does in the variant.
- **The swap is checked first**: the logged resolve's SPIR-V must be the measurement module's.
  Without the swap bits 17 to 19 are the water's three measurement bits, a different wrong picture.
- **The ids** of a counted frame must be a plain frame's.

**What the flight fills in**, by kind of surface (ground, trunks and rock, crowns, blades): pixels;
levels, probes and hits a pixel; the share with two faces; the share of levels that are empty; reads
one after another, mean and the 95th percentile; and, over each 2 x 2 block whose four pixels are
one pair, the block's probes against its largest pixel's, which is what one read a block leaves.

**What the table decides.** The levers of [What removes probes, costed](#what-removes-probes-costed)
do not remove the same thing, and the count says which one is large:

| if the walk shows | the lever | what it removes |
|---|---|---|
| most pixels at three or four levels | the young walk's length: a cap, or a start at the level the last frame found whole | whole steps of the chain, two reads each |
| many empty levels | the same, or a word that says a level holds nothing here | one read a level, and eight probes |
| one level of eight hits, near a face's edge or not | a level's eight corners in one bucket | probes in flight together, not the chain |
| most blocks one pair, their pixels alike | one read a block, R224's held form | three quarters of those blocks' probes, no step of the chain for the pixel that reads |

**Scaling down.** The count adds no memory. Each lever above but the block's leaves the cache's
size alone, and a smaller cache evicts more, which makes more empty levels and longer walks: a card
with less memory stands nearer the walking column than the standing one.

## R430: a level's corners read together

Roadmap [R430](../roadmap.md), 2026-12-22. **Built; the cases that need no device pass. Not yet
run on a card, and not flown.** Every figure below that is not cited to a flight or to a build is a
count from the source.

**The question.** [What one probe is](#the-probes-a-pixel-makes) counts a level as two waits,
because its eight corners do not depend on each other. The code does not ask for them that way.
`gi_read_level` looks up a corner's keys, leaves the turn if the key is absent, reads the cell, adds
it, and goes on to the next corner, so as written a level is up to **sixteen** reads one after
another, and a walk of four levels sixty-four. A driver may move a load above a branch it can prove
harmless, or it may keep the written order; the source cannot say which. R299 took 20 to 30 % of the
walk's probes away and the resolve became dearer
([above](#r299-a-levels-probes-shared-across-a-quad)), so the *number* of probes is not plainly the
price. How many are waited for in turn is the other candidate, and it can be changed without
changing which cells are summed.

**The forms.** `renderer.gi.corners` (0, the default, and the one width the frame's modules hold,
4, below) becomes the specialization constant
`gfx::k_spec_gi_corners` on the traced resolve's pipelines and the bounce's sample pass, whose hits
read the cache by the same function. Under 4 or 8 that many corners' key blocks are asked for with
no branch between them, each block is compared down to a slot by selects, their cells are asked for
the same way, and **today's own summing loop** takes each corner's words from what is held. A corner
of zero weight, or with no cell, is loaded too and dropped where the loop dropped it before: its
bucket is always an address inside the cache, and a corner with no cell reads its bucket's first
one. The order of the sum, its expressions and its tests are the loop's, written once.

| the form | waits a level, by the source | held while the keys are waited for | held while the loop sums |
|---|---:|---:|---:|
| 0, in turn | up to 16 | one block, a key and a bucket: 10 words | one cell's 2 words |
| 4 | 4 | four of each: 40 | 8 (12 with the measured spread) |
| 8 | 2 | eight of each: 80 | 16 (24 with the measured spread) |

The words are the most a form can hold by its text, and the driver may hold fewer. They matter
because the forest's resolve is given 168 registers a thread and spills already (720 bytes of local
memory, at the head of this page): a form that raises that count lowers the warps an SM holds, and
pays for its shorter chain with them. That is why there are two widths: four holds half as much for
twice the waits.

**One width a module.** A form's text stands in every module that
reads the cache, and the resolve inlines the read many times over. With both widths the forest's
module grew by two thirds, and the unit that embeds it came to more memory in one compiler than the
build allows one step (`build.shader_pool`). So the bench's module holds both widths, since it is what
chooses, and the frame's modules hold one (`GI_CORNERS_WIDTHS`, gi_cache.slang; `gfx::k_gi_corners_width`):

| the forest's module holds | SPIR-V, bytes | over none |
|---|---:|---:|
| no form | 7,248,084 | |
| 4 | 8,446,252 | 1.20 MB |
| 8 | 9,185,672 | 1.94 MB |
| both, as first written (one function, a test inside it) | 12,055,704 | 4.81 MB |
| both, a function each | 10,228,976 | 2.98 MB |

It is 4 until the bench has spoken, as the smaller text and half the held words. Should the bench
favour 8, that is three lines: the shader's define, the constant, and the setting's choice, which a
`static_assert` ties to it.

**What is not changed**: the key, the bucket's layout, the insert, the fold, the ladder's rules and
the order of the levels. The next level is still asked for only once this one is known.

**The bench goes first.** `gfx.occupancy.corners` ([bench](../subsystems/bench.md#the-occupancy-reference-loads-engine_gfx_bench))
calls `gi_read_face` itself, from the same source file the resolve includes, over a table of 2^25
cells that the card fills with a heightfield's cells through the cache's own insert. A thread is a
pixel of a view, ten pixels a cell, the group a block of 16 by 8 neighbours; it makes twelve reads,
each of a view laid elsewhere on the ground and each waiting for the one before, so that the only
reads that can overlap are a level's own. It runs at the resolve's twelve warps an SM, at one level a
read and at three, in the order 0 4 8 8 4 0.

The table's size is chosen by what a read can touch, not by its 1.1 GiB: by arithmetic its keys are
128 MiB and one level's cells about 140 MiB, together nearly three times the RTX 5090's L2 of 96 MiB,
so a view laid anywhere finds about a third of its ground there from the views before it. The four
dispatches of a submit read places of their own for the same reason; with one salt between them,
three of the four would have read only what the first had brought in.

*What it can and cannot say.* It is a favourable case for the forms: twelve warps leave the card
little else to do while one waits, and the shader round the read is small, so holding the blocks
should spill nothing (the bench prints the registers and the local memory, which say). Neighbouring
pixels share their cells as they do in a frame, so the first read of a patch should mostly go to
memory and the rest be answered by the caches. How often a frame's own read goes to memory is not
known. **So a bench that shows nothing stops the row, and one that shows a gain does not finish it.**

*The rule, set before the run.* The bench is run in two processes, quiet both times: a line pools a
form's two turns in the order above, so only a second process shows how far a figure repeats. The
*noise* at a number of levels is the larger of form 0's 10th to 90th percentile and the distance
between its two processes' medians. The row stops, and the switch and the forms go, if either holds:

1. at one level and at three, neither 4 nor 8 has a median under form 0's by more than the noise, in
   both processes. The driver already overlaps the reads, or the card does not wait for them; the
   bench cannot tell the two apart, and either closes the question;
2. the better width's gain at three levels, the walk's shape, is under **9 %** of form 0. The flight
   below asks for 0.3 ms of a read that is at most 3.32 ms, which is 9 %, and the bench is the
   favourable case, so a smaller gain here cannot become that one.

Either way this section keeps the figures.

| the bench | 0, ms | 4, ms | 8, ms | registers 0 / 4 / 8 |
|---|---:|---:|---:|---:|
| one level | owed | owed | owed | owed |
| three levels | owed | owed | owed | owed |

**Off must be free.** The SPIR-V of **every** resolve module grows by the forms' text whatever the
switch says, the untraced ones too, since the cache's read stands in all of them behind a test made
at run time (`scene_ambient`), and so does that of both sample modules. The driver should fold the
forms away where the constant is not set. That is a claim until it is read: the forest's resolve and
sample pipelines at 0 must hold the registers and the local memory they held before the change, and a
binary of the same size. If they do not, off is not free and the row stops there.

*The text is paid for as well*, at every build and at a load with no pipeline cache, by those who
never set the switch. R299's forms were text in this same read, and slangc's time on the forest's
module went from 211.9 to 394.8 s ([above](#r299-a-levels-probes-shared-across-a-quad)). So the
forest's module's slangc seconds and peak memory, and its pipeline's first compile in the driver, are
read at 0 against the base's before anything is flown:

| the forest's module, off | before | after |
|---|---:|---:|
| slangc, s | owed | owed |
| slangc's peak, MiB (the build refuses over 4,096) | owed | owed |
| the driver's first compile, s | owed | owed |
| registers, local memory, binary | owed | owed |

**What holds it.** Without a device: `renderer: the bounce's corners reach the pipelines that read
its cache, unset at 0` (`scene_pipeline_list_tests.cpp`) holds the constant to the two kinds of
pipeline that read the cache and to neither at 0, and `renderer: a level's corners are summed by one
loop, however many are read together` (`ground_parts_tests.cpp`) reads the source for the one loop
and for the measurement module of [R224's count](#r224-a-pixels-read-counted) taking form 0 always,
so its probes and hits mean one thing. On a card: the bench's smoke run requires every form's words
to be form 0's, and `gi cache: a level's corners read together draw the bytes of the read in turn`
(`gi_cache_tests.cpp`) draws the rock on its slab and the stand of crowns at 0, 0 again and the width,
over a cold cache and a filled one, the rock with the measured spread off and on (a crown never reads
it), and holds ids and colours to the byte. The class fold's own pipelines carry the constant by the
same rule and **no case holds that**: the forms draw the same bytes, so a picture cannot show it
missing. **On a device without ray queries or cluster acceleration structures that last case says so
and returns, which CTest shows as a pass**: green there says nothing about the forms. One risk only
the card can judge: the forms are separate programs, and a driver that fuses a multiply and an add in
one and not in the other would part them in a last bit.

**What the flight must show**, on the forest at 3840 x 2160 with traced primaries and shadows, the
bounce on and the accumulation off: three interleaved pairs of 0 against the better width, walking
and standing. It is kept if the walk's resolve (3.19 to 3.32 ms of it is this read, R316, R319) is at
least 0.3 ms shorter and the standing one no more than 0.05 ms longer, with no byte different and
the registers not over 168. Otherwise it goes, and this section says what it cost.
The frame's modules are first given the width the bench favours, if that is not the one they hold.

**Scaling down.** The forms add no memory on the device. A card with fewer registers an SM has more
to lose from a wide form, and one whose cache is smaller walks more levels and has more to gain from
a shorter chain, so the better width on one card is not taken for the better width on another.