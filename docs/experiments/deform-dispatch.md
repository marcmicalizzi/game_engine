# What the deform and motion pools are dispatched over (R295)

Roadmap R295, 2026-12-01. The deformed-vertex pool pass (`domain/gfx/shaders/deform.slang`,
`deform_main`) and its second run for the motion pass, the **motion pool** (the same pipeline and
the same indirect arguments over last frame's inputs; renderer.md, "The deformed-vertex pool" and
"Sampling over time: the inputs"), read 0.6 and 0.6 ms on the forest staging standing and 1.2 and
1.2 ms walking, at 7 to 10 % issue, in the by-pass read of 2026-12-01
([frame waits](frame-waits-on-the-card.md), "The forest by pass"). This page says what those
dispatches are made of, then what changes when they are made over the deforming entries alone.

## What a pool dispatch is made of

**One workgroup of 128 threads per entry of a run of the visible list.** The renderer folds each
view's count word of a run into the pass's indirect arguments ("deform args", T165) and the pass
dispatches that many groups, one per (instance, cluster) entry the cull kept, whatever the entry's
instance is. The allocator before it (`deform_alloc.slang`, R104) has already given each deforming
entry its block and every other entry `k_no_pool_slot`, so the pass's first reads decide whether the
group does anything:

| Step | What a thread reads | Bytes | Depends on |
|---|---|---|---|
| 1 | the run's count word | 4 | nothing (the same word for every group) |
| 2 | `visible[entry]`: the pair | 8 | the group's index |
| 3 | `instances[pair.x]`: the `InstanceDesc` | 96 | step 2 |
| — | a **rigid** instance's group returns here | | |
| 4 | `slots[visible_offset + entry]`: the block | 4 | step 3's branch |
| — | an entry with no block (the budget, the far field at rest, a cascade's rest) returns here | | |
| 5 | the `DeformDesc`, the `MeshDesc`, the `ClusterDesc` | 48 + 64 + 48 | steps 3 and 2 |
| 6 | the first vertex's own data: its quantized position (and its attributes) | 6 to 12 | step 5 |
| 7 | the stage's data for it: a terrain level and its heights, a tree's motion record and then its part's pose, a blade's root, a skin binding and then its joints, a live grid's state | 16 to 80 | step 6 or 5 |

So **a deforming thread waits on five to seven dependent global reads before its first vertex is
written**, and the first three are paid by every entry's group, a rigid one's included: 128 threads
that read the same two addresses (the hardware broadcasts them) and leave. A cluster of 64 vertices
or fewer leaves at least half of its group's threads with no vertex at all (`for (i = lane; i <
vertex_count; i += 128)`), and geometry's cluster bound is 255 vertices, so a group of 128 never
covers a large cluster in one step either.

What the table does not say is how many of a frame's entries are which, nor how large the clusters
that do deform are. Those are counted below.

## The counts, and how they are taken

**By the census, not on the frame's path.** `engine-view --benchmark ... --census` flies the path a
second time, untimed and one frame at a time, reading each frame's visible list back
(`renderer::VisibleCensus`, flythrough.h). Since R295 the census also reads the same runs' pool
slots (`deform_slots`) and counts, over every counted frame, the drawn runs' entries and the shadow
casters' run's by what their instance's deform record runs — rigid, terrain, a swaying tree, a
field's blades, a skin, a live water grid, a water body's waves, anything else — and whether the
entry got a block, and the placed entries' cluster vertex counts in sixteens. It logs the running
totals as `census deform` every 60th counted frame and the run's whole when the census ends (two
lines, the drawn runs' and the casters'). The cascades' runs are not in the census (it never
copied them); their entries are in the frame's `deform_entries` with the rest.

The census is a measurement and changes nothing a frame does: a flight without `--census` runs no
line of it.

## The dense list

**Where it is written: where the blocks are given.** The allocator's third pass
(`deform_alloc_place_main`) already decides, entry by entry, which entries get a block. With
`gfx::DeformAllocParams::dense` set it also appends each placed entry's index in the whole visible
list to a list of that dispatch's own: a tile counts its placed entries in shared memory, reserves
its run of the list with one atomic on the list's count, and writes them. The count is zeroed by the
second pass, the one workgroup that runs between the two. Four lists a frame (the camera's three
runs and the cascades'), each a 16-byte header and a word an entry of the runs it covers, live behind
the slots in the same buffer, `deform_slots`, so the buffer every mesh record names is unchanged
and the lists follow the runs' capacity wherever the slots do (`GpuScene::deform_slot_bytes`,
`deform_dense_offset`). That doubles the buffer: four bytes more for every entry of the whole list.

**How the pool pass reads it.** `DeformParams` is at its 128-byte push limit, so the list costs it no
field: `max_entries`'s top bit (`gfx::k_deform_dense_entries`) says the pass reads its entries from a
list, `visible_count` then names the list's header (its count, then the entries from byte 16),
`visible` the whole visible list and `visible_offset` 0. Past the first lines of `deform_main` the
pass is the run's pass, read for read: the same pair, the same instance, the same slot word, the same
chain, so the bytes it writes are the run's. One dispatch covers every view of a run (the list is
per allocator dispatch, which covers them all), timed in view 0's zone; its arguments are folded from
the list's count by the same fold pass, now behind the allocator rather than before it. The motion
pool's second dispatch takes the same arguments, as it always has.

**The order of the list is the atomics'**, and nothing reads it: an entry writes its own block
whichever group takes it, which is the same argument that makes the allocator's order invisible while
the cut fits.

**Why the fold now stands behind the allocator, and why that is safe.** W147 put every fold of a
run's count first after the cull, before the allocator, because a fold behind the allocator once
read the frame's reset zero instead of the cull's count (renderer.md, "The pool's arguments"; the
cause was never settled). The list's fold reads no cull count at all: it reads the list's own
count word, which the allocator's second pass zeroes and its third pass adds to, so the fold has to
come after both, and the render graph orders it there by the `deform_slots` write the two passes
declare and the read the fold declares. The runs' folds are where W147 put them, list on or off.
The case below draws a swaying palm with the list on and off and compares the two id pictures
pixel for pixel, which is the symptom W147's fault showed (a tree torn where its pool went
unfilled); the palm case W147 named (`flora motion: a calm palm under traced shadows draws the
rigid palm's ids`) was not run with the list on, since nothing outside it sets the switch.

**`renderer.deform.dense`** (off) is the switch: off, the pool and the motion pool are dispatched
over the runs as before; on, over the list. It lands **off**, for three reasons. Until the case
below was made able to fail and passed (2026-12-02), that the pools hold the same bytes either way
was a claim and not a measurement. The pairs flown with it were never quiet: the pools' zones fell
in every one and the frame's mean span by 0.5 to 0.8 ms walking, but the walk's median span moved
both ways inside the flights' spread and the board drew 3 to 11 W more with the list on (below).
And the case that
holds the folded dispatch past 65,535 workgroups ("dynamic instances: indirect dispatches fold past
65,535 workgroups, the same picture") holds the pool's arguments to the runs' count (291,600
workgroups there) and has not been taught the list: with the list on, that scene's pool folds only
the entries that got a block (11,377, the rest overflowing its budget), so it no longer folds past
65,535 groups at all, and the list's own fold past the limit is exercised by no case. Turning it on
is proposed as its own row, **R302**: a fold case that holds both states, the list's on a scene
whose placed entries pass 65,535, and three quiet interleaved pairs. A scene with nothing deforming
has no pool passes at all, either way.

**The case** (`systems/renderer/tests/deform_dense_tests.cpp`): a scene of the dunes as a terrain
level, a swaying palm, a skinned bar posed by a frame's joints and a rigid bar, drawn with the list
off and on, on two renderers, under the frame's own shadows and then, where those were not the
maps, under the cascaded maps, so the cascades' list is compared on every tier. Each side draws
three frames, three more counted for allocations and device buffers (none allowed), then **fills
the pool, the normal pool and the motion pool with a sentinel** and draws the compared frame: a
second scene on the same device can be handed the first one's freed memory at the same offsets, so
without the fill a block the list's dispatch skipped could still hold the other side's right bytes.
Every block of every camera run and every cascade is read back with the pair it holds — its pool
positions, its normal-pool words and, for a camera run, its motion-pool positions — and must hold
no sentinel; the two sides are compared by (view, run or cascade, instance, cluster), since the
visible list's order is the cull's atomics' and differs between any two frames. On the list's side
each dispatch's list is read back from behind the slots and must be exactly the whole-list indices
of the entries that dispatch placed. The scene must hold rigid, terrain, swaying and skinned
entries on both sides, and the two id pictures must be the same.

**What it read** (2026-12-02, `msvc-debug`): on the RTX 5090, under traced shadows 27 blocks for
28 camera entries and under the maps 78 blocks (53 of them the cascades'), none differing, none
unwritten, every list exactly its dispatch's placed entries, the id pictures the same, and no
allocation or device buffer over the settled frames on either side; with the Titan Xp's profile
(the maps) the same 78 blocks, none differing. With the one line of `deform_main` that reads an
entry through the list taken out, it fails as it should: 3 of the 27 blocks and 53 of the 78 hold
the sentinel and differ from the runs' side. The id pictures stayed the same even then, which is
why the blocks are compared and not only the picture.

**Memory, list on or off.** `deform_slots` carries the four lists whether the switch is on or not,
so it doubles for every scene with a pool: four bytes more for every entry of the whole visible
list (every view's three runs and every cascade's, at the runs' capacity) and 64 for the headers,
bounded by the runs' capacity as the slots are. On the forest staging's walk the load logs
`slot_bytes` 17,062,792 where it was 8,531,364 before: 8.1 MiB more resident.

## The counts on the forest's walk

**The forest staging's grounded walk** (2026-12-01, 23:00 to 23:30; RTX 5090; this row's
`msvc-release` engine-view copied out, offscreen at the owner's settings, the 80 s walk resampled to
240 frames, the census's second pass over them). Summed over the 240 counted frames:

| Entries | Drawn runs | Per frame | Share | Shadow casters' run | Share |
|---|---|---|---|---|---|
| rigid | 68,315,385 | 284,647 | 68.8 % | 219,813,460 | 98.7 % |
| a field's blades with a block | 17,567,273 | 73,197 | 17.7 % | 0 | |
| a field's blades at rest (no block) | 11,847,689 | 49,365 | 11.9 % | 0 | |
| a swaying tree | 930,246 | 3,876 | 0.9 % | 2,291,329 | 1.0 % |
| terrain | 481,252 | 2,005 | 0.5 % | 534,792 | 0.2 % |
| a water body's waves | 168,155 | 701 | 0.2 % | 0 | |
| skin, live water, anything else | 0 | 0 | | 0 | |

So **four groups in five that the drawn runs dispatch do nothing** (80.7 %: the rigid entries and the
field's blades the far-field rule put at rest), and **98.7 % of the casters' run** does nothing; the
dense list dispatches the other 19.3 % and 1.3 %.

**The placed entries' clusters are 49 to 64 vertices**: of the drawn runs' 19.15 million placed
entries, 18.34 million (95.8 %) fall in that bin, 0.25 million in 17 to 32, and the terrain's
0.48 million are clusters of tile and ring meshes the CPU's scene does not hold (counted unknown);
none has more than 64. A group of 128 threads therefore leaves at least half its threads with no
vertex for nearly every entry it runs, which says a group of 64 would do the same work with half the
threads. A group's size is one `numthreads` and one stride in `deform_main`, but it changes what
every deforming entry costs and wants its own pair, so it is proposed as its own row (R300) and not
flown here.

**The counts are the census pass's own frames.** The census flies the path a second time and
counts what that pass's frames drew; on this walk all 240 of them drew a list other than the timed
pass's frame at the same index (`census_mismatched_frames` 240 of 240: the wind and the streaming
move on between the two passes), so the shares are of the walk, not of the timed frames.

## The pairs on the forest

**Three walk pairs and one standing pair**, flown interleaved (off, on, off, on, ...) on
2026-12-01 and 12-02 between 23:00 and 02:30, each side its own load of the forest staging at the
owner's settings (3840 × 2160, `--raster rt --shadows rt`, the bounce with its guide and memory,
accumulation, micromaps), the same copied-out `msvc-release` engine-view on every side. That binary
was built from the dense list's commit while the switch's default was still on, so every flight
names `renderer.deform.dense` explicitly, `false` or `true`; the code it ran is the list's as
committed. The walk is the grounded walk resampled to 240 frames, the standing pose the lake held
for 150 s resampled the same way, each flown three times after 60 warm-up frames: 720 frames a
side. **Never quiet, and every figure an upper bound**: other rows built and flew all night, other
processes took 15 to 67 % of the CPU at a flight's start or end, and free physical memory stood
under the 24 GB a staging load waits for at every start but one (4.7 to 22 GB, and 30 GB for the standing list-on side; the first pair's list-off
side began at 11.7 to 12.3 GB with two other rows' flights ahead of it for the card, its list-on
side at 4.7 GB). The first pair also ran the census pass after its timed frames.

How the figures are read from each frame's record: `deform` is the sum of the zones named `deform`
(and `deform.1` to `deform.7`, which these one-view flights never have); `motion` the zones
`motion` (the motion pass) and `motion pool`; the frame is the GPU span (`gpu_frame.span_ms`); each
a median, mean and p95 over the 720 frames. With the list on, a run's whole deform time lands in
zone `deform` (view 0's) whatever the views. Board power is `nvidia-smi`'s, the median of the
samples at 80 % utilisation or more over the flight (25 to 31 of them), another instrument than
the owner's meter on the cable.

| Walk (ms; median / mean / p95) | deform | motion | frame (GPU span) | board W |
|---|---|---|---|---|
| pair 1, list off | 0.582 / 1.036 / 2.098 | 0.811 / 1.248 / 2.291 | 20.33 / 21.00 / 26.46 | 375 |
| pair 1, list on | 0.360 / 0.596 / 1.095 | 0.665 / 0.834 / 1.327 | 20.64 / 20.47 / 25.02 | 386 |
| pair 2, list off | 0.832 / 1.154 / 2.192 | 1.115 / 1.398 / 2.457 | 21.36 / 21.42 / 26.87 | 383 |
| pair 2, list on | 0.414 / 0.654 / 1.207 | 0.700 / 0.888 / 1.420 | 20.71 / 20.63 / 25.48 | 386 |
| pair 3, list off | 0.757 / 1.117 / 2.183 | 0.997 / 1.355 / 2.439 | 20.75 / 21.14 / 26.70 | 379 |
| pair 3, list on | 0.425 / 0.635 / 1.166 | 0.711 / 0.866 / 1.375 | 20.65 / 20.57 / 25.13 | 386 |

| Standing, one pair (ms; median / mean / p95) | deform | motion | frame (GPU span) | board W |
|---|---|---|---|---|
| list off | 0.544 / 0.555 / 0.617 | 0.707 / 0.734 / 0.912 | 17.00 / 17.20 / 18.46 | 413 |
| list on | 0.017 / 0.017 / 0.019 | 0.187 / 0.203 / 0.301 | 15.98 / 16.13 / 17.34 | 424 |

**Walking**, the deform zone's median fell by 38 to 50 % and its p95 by about half in every pair,
and the motion zones' median by 18 to 37 %; the frame's mean span fell 0.5 to 0.8 ms in every
pair and its p95 1.4 to 1.6 ms, while its median moved +0.31, −0.65 and −0.10 ms, inside the flights'
own spread (a single forest pose read 17.35 to 18.63 ms of span in four single flights on
2026-11-30). **Standing**, nearly nothing at the lake deforms: the list's dispatch costs 0.017 ms
where the runs' cost 0.544, the motion zones fall from 0.707 to 0.187 ms, and the span's median
falls 1.03 ms, which is the two zones' 1.05 ms of saving to within the noise; that is one pair,
not three, and the standing pose's counts were not taken. **The board drew 3 to 11 W more with the
list on** in every pair, the same work done in less time; on the walk that is about 1 to 3 %.
These are pairs on a machine that was never quiet; the frame's saving is shown in the means and
the standing pair, not yet in a quiet median, which is what R302 asks for before the default
moves. The meadow's pairs and a labelled capture a side were not flown.