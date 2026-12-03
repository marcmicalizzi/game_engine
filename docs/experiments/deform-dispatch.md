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
rigid palm's ids`) was not run with the list on until R302 (below), since nothing outside it set the switch.

**`renderer.deform.dense`** is the switch: off, the pool and the motion pool are dispatched over
the runs as before; on, over the list. **It is on by default since R302** (batch 84's join, 2026-12-04:
the fold held in both states and the quiet pairs hold the criterion; "The list by default" below); it landed **off** with
R295, for three reasons. Until the case
below was made able to fail and passed (2026-12-02), that the pools hold the same bytes either way
was a claim and not a measurement. The pairs flown with it were never quiet: the pools' zones fell
in every one and the frame's mean span by 0.5 to 0.8 ms walking, but the walk's median span moved
both ways inside the flights' spread and the board drew 3 to 11 W more with the list on (below).
And the case that
holds the folded dispatch past 65,535 workgroups ("dynamic instances: indirect dispatches fold past
65,535 workgroups, the same picture") held the pool's arguments to the runs' count (291,600
workgroups there) and had not been taught the list until R302's fold case (below): with the list on, that scene's pool folded only
the entries that got a block (11,377, the rest overflowing its budget), so it no longer folded past
65,535 groups at all, and the list's own fold past the limit was exercised by no case. Turning it on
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
every deforming entry costs and wants its own pair, so it is proposed as its own row (R303) and not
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

## The pairs again, behind the harness's quiet gate (R295's second leg)

**Three walk pairs and two standing pairs** (2026-12-02, 03:10 to 04:46), flown as the pairs above —
the same copied-out `msvc-release` engine-view built from the dense list's commit, `renderer.deform.dense`
named `false` or `true` on every flight, the same staging, settings, paths and 720 frames a side, the same
reduction — but each flight behind the harness's quiet gate (`--wait-quiet 90 --require-quiet`, checked after
the load and before the timed pass, the GPU lock held), retried when it refused. A flight is called quiet
when its own `machine_state` says so at both ends (others' CPU at most 10 %, the card at most 20 %, the lock
the flight's own), and **a pair is quiet only when both its flights are**. Four of the five pairs began quiet;
two ended busy (a walk's list-off side ended at 12 % others, and a standing list-on side at 100 %, a large
build having started inside its timed frames), so **two walk pairs and one standing pair are quiet**. Other
work held the card between the flights (never during one: the GPU lock), and three tries were refused by
the gate and measured nothing.

| Walk (ms; median / mean / p95) | deform | motion | frame (GPU span) | board W | quiet |
|---|---|---|---|---|---|
| pair 1, list off | 1.000 / 1.343 / 2.979 | 1.272 / 1.585 / 3.205 | 21.54 / 21.92 / 28.13 | 373 | yes |
| pair 1, list on | 0.387 / 0.611 / 1.111 | 0.640 / 0.837 / 1.347 | 20.46 / 20.50 / 25.26 | 388 | yes |
| pair 2, list off | 0.708 / 1.118 / 2.217 | 1.020 / 1.359 / 2.453 | 21.15 / 21.25 / 26.71 | 378 | yes |
| pair 2, list on | 0.510 / 0.672 / 1.163 | 0.800 / 0.910 / 1.395 | 20.77 / 20.52 / 25.16 | 383 | yes |
| pair 3, list off | 0.698 / 1.121 / 2.240 | 0.992 / 1.361 / 2.498 | 20.97 / 21.34 / 26.96 | 383 | no (end: 12 % others) |
| pair 3, list on | 0.415 / 0.633 / 1.161 | 0.717 / 0.865 / 1.379 | 20.55 / 20.39 / 24.83 | 385 | yes |

| Standing (ms; median / mean / p95) | deform | motion | frame (GPU span) | board W | quiet |
|---|---|---|---|---|---|
| pair 1, list off | 0.546 / 0.576 / 0.622 | 0.741 / 0.750 / 0.896 | 16.96 / 17.22 / 18.54 | 409 | yes |
| pair 1, list on | 0.017 / 0.017 / 0.019 | 0.187 / 0.197 / 0.244 | 15.88 / 16.19 / 17.74 | 421 | yes |
| pair 2, list off | 0.534 / 0.551 / 0.622 | 0.714 / 0.730 / 0.896 | 17.04 / 17.19 / 18.05 | 403 | yes |
| pair 2, list on | 0.017 / 0.017 / 0.019 | 0.185 / 0.186 / 0.192 | 15.91 / 15.97 / 16.34 | 388 | no (end: 100 % others) |

**What they say against the busy pairs.** Walking, the deform zone's median fell 61 and 28 % in the two
quiet pairs (41 % in the third), against 38 to 50 % busy; the motion zones' 50 and 22 % (28 %); the frame's
mean span 1.42 and 0.73 ms (0.95 ms), against 0.5 to 0.8 ms busy; and the board drew 15 and 5 W more
(1 W), against 3 to 11 W. **The walk's median span fell in every pair this time**, by 1.08 and 0.38 ms in the
quiet pairs (0.42 ms in the third), where busy it moved +0.31, −0.65 and −0.10 ms. The list-off sides' own
median span still spread 0.56 ms (20.97 to 21.54), so two of the three falls are inside that spread, and the
largest saving in every column is the first pair's, whose list-off side read high in every zone (a deform
median of 1.000 ms against 0.708 and 0.698 in the other two). Standing, the quiet pair reads as the busy one
did: the list's dispatch 0.017 ms where the runs' cost 0.546, the motion zones 0.741 to 0.187 ms, the median
span down 1.09 ms (1.03 busy), the board 13 W up; the second, not quiet, pair agrees on every zone and on the
span (−1.13 ms).

So **the quiet pairs confirm the busy ones in sign and in order of size**: the zones' saving, a mean span
saving of the same size or larger, and a board drawing a few watts more for the same work in less time. They
add that the walk's median moves down too, though by an amount the flights' own spread still covers in two
pairs of three. They are **fewer than R302 asks**: two quiet walk pairs and one quiet standing pair, not three
of each. For turning the list on by default (R302) the measurement is therefore nearer but not complete, and
the other half of that row — a fold case that holds both states, the list's past 65,535 workgroups — is
unchanged by these flights. The meadow's counts and pairs and a labelled capture a side were not flown.
The group of 64 threads stays its own row, R303.

## The list by default (R302)

R302 asked for three things before the switch's default moved: a case that holds the list's own
fold past 65,535 workgroups, three quiet interleaved pairs of each pose on the forest, and the
meadow's counts with a labelled capture a side.

**The fold, in both states.** "dynamic instances: indirect dispatches fold past 65,535 workgroups,
the same picture" (`dynamic_instances_tests.cpp`) now draws its 32,400 boxes with the software
rasterizer twice, the list off and on, both named, before the vertex path. Off, the pool's
arguments are held to the run's count as before. On, the scene is given a pool of 96 MiB, so that
the allocator places more than 65,535 of the run's entries and the list's count folds: the
arguments are read back and held to that count, which is read from behind the slots and must be
the number of entries whose slot word names a block. On both sides the pool is filled with a
sentinel before the compared frame and every placed block is read back: a block still holding the
sentinel is one the dispatch was meant to write and did not, which is how a row of the fold the
pass never ran would show (the picture alone could hide it, since the boxes are deformed by the
identity). On the RTX 5090 (2026-12-03, `msvc-debug`) the run's side placed 11,377 of 291,600 entries and folded the run's 291,600 groups as `{32768, 9, 1}`; the list's side placed 136,523 and folded them as `{32768, 5, 1}`; no placed block was left unwritten on either side, and both pictures held the software rasterizer's contract against the hardware path. The same with the Titan Xp's profile. With `deform_main`'s `folded_group` taken out (the group's x alone, so every row past the first ran the first row's entries again), the list's side left 103,755 of its 136,523 blocks unwritten — exactly the entries past 32,768 — and its picture failed the contract; the run's side passed even so, since all 11,377 of its placed entries stand in the first row, which is why the list's side had to be given a pool that places past the limit.

**W147's palm** ("flora motion: a calm palm under traced shadows draws the rigid palm's ids")
names no switch and runs whatever the default is; it was run with the list on, on both tiers (2026-12-03: 3,793 pixels of the rigid palm, none named differently; the Titan Xp's profile traces no rays and skips it).

**The quiet pairs were not flown.** Six more flights of R295's binary and argument list, behind
the harness's quiet gate (`--wait-quiet 90 --require-quiet`), were tried at the head of the night
of 2026-12-02 on the forest, and every one of their twelve tries was refused as busy by the gate:
others' CPU stood at 23 to 59 % with other work running. So the quiet figures are the two walk pairs
and one standing pair of R295's second leg above, and the further pairs are owed: three quiet pairs a pose in all, R295's two walk pairs and one standing pair
counting among them. What they have to show for the list to be the default, against the same pair's list-off side, flown interleaved with
the same binary and both sides quiet by the record's own `quiet` (a pair with a side that is not quiet is left out and
does not count): the `deform` zone's median down
by at least 25 % in every walk pair and 90 % in every standing pair; the `motion` zones' median
down in every pair; the frame's median span not up in any pair; the mean, over a pose's quiet pairs, of each pair's
median-span saving at least 0.3 ms walking and 0.8 ms standing; the board's median power up by no more than
5 % in any pair. The 25 % sits just under the weakest quiet walk pair read so far (28 %): it was set
beside the data. If any pair or any pose fails a clause, the default's commit is dropped, which
keeps the default off (the switch's default is moved by its own commit, and taken back by dropping it).

**Six more flown, none of them a quiet pair** (2026-12-03, 05:42 to 06:01; no agent and no build
alive on the machine, the same binary, argument list and gate, none refused). Every flight began
quiet (others' CPU 7.6 to 9.3 %) and five of the six ended past the gate's 10 % (11.3 to 18.4 %; the
sixth, a standing list-off side, ended at 9.4 %), so by the record's own `quiet` none of the three
pairs counts, and the quiet pairs stay at two walking and one standing: **not decided, pairs owed,
and the default's commit was left off at the batch's join.** The idle machine itself stood at about
9 % that hour: a test process a reader of the batch had left spinning held 2.8 % (one core of 36)
and the desktop's own programs the rest. The card was not idle either (3 to 4 % and an SM clock of
712 to 832 MHz at a flight's start, where R295's flights started at 0 % and 225 to 270 MHz).

| Flight (ms; median / mean / p95) | deform | motion | frame (GPU span) | board W | others' CPU, start / end |
|---|---|---|---|---|---|
| walk, list off | 0.796 / 1.222 / 2.522 | 1.121 / 1.481 / 2.709 | 22.86 / 23.06 / 29.03 | 373 | 9.3 / 12.3 % |
| walk, list on | 0.435 / 0.663 / 1.263 | 0.739 / 0.907 / 1.495 | 22.24 / 22.27 / 27.69 | 372 | 7.6 / 11.3 % |
| standing 1, list off | 0.616 / 0.732 / 1.080 | 0.734 / 0.894 / 1.357 | 18.70 / 18.81 / 20.48 | 387 | 8.9 / 12.0 % |
| standing 1, list on | 0.017 / 0.026 / 0.021 | 0.188 / 0.209 / 0.401 | 17.33 / 17.62 / 19.63 | 405 | 9.0 / 18.4 % |
| standing 2, list off | 0.757 / 0.790 / 1.055 | 0.916 / 0.956 / 1.358 | 19.07 / 19.17 / 20.89 | 388 | 7.9 / 9.4 % |
| standing 2, list on | 0.017 / 0.021 / 0.019 | 0.188 / 0.210 / 0.401 | 17.41 / 17.71 / 20.71 | 403 | 8.9 / 12.7 % |

Left out of the criterion as they are, the three pairs read as every pair before them: the `deform`
zone's median down 45 % walking and 97 and 98 % standing, the `motion` zones' 34, 74 and 79 %, the
median span down 0.62, 1.37 and 1.66 ms, the board −0.3, +4.7 and +3.8 %. Their spans stand 1.3 to
2.1 ms above R295's on both sides (22.86 ms walking with the list off against 21.15 to 21.54), which
is the session's own shift and not the list's (roadmap T275). Still owed: one quiet walk pair and two
quiet standing pairs, flown when the idle machine reads under the gate's 10 % with room to spare.

**Twelve more on the merged binary, and the default moved** (2026-12-03, 21:23 to 21:55; batch 83's
gated `msvc-release` engine-view, the binary that batch merged, the same argument list and gate; no
agent and no build alive, batch 84's agents not yet started). Four standing pairs and two walk
pairs, interleaved. By the record's own `quiet` **three standing pairs and one walk pair count**:
the first standing pair's list-on side ended at 15.8 % of others' CPU and the second walk pair's at
13.9 %, and those two pairs are left out.

| Flight (ms; median / mean / p95) | deform | motion | frame (GPU span) | board W | others' CPU, start / end |
|---|---|---|---|---|---|
| standing 1, list off | 0.536 / 0.547 / 0.734 | 0.701 / 0.700 / 0.916 | 17.15 / 17.45 / 19.02 | 403 | 4.9 / 4.3 % |
| standing 1, list on | 0.014 / 0.015 / 0.018 | 0.177 / 0.191 / 0.335 | 16.21 / 16.49 / 18.16 | 418 | 2.3 / 15.8 % |
| walk 1, list off | 0.732 / 1.094 / 2.075 | 1.027 / 1.341 / 2.339 | 21.31 / 21.52 / 26.93 | 375 | 3.7 / 2.1 % |
| walk 1, list on | 0.406 / 0.619 / 1.148 | 0.675 / 0.842 / 1.371 | 21.00 / 20.74 / 25.50 | 388 | 6.9 / 2.5 % |
| standing 2, list off | 0.536 / 0.551 / 0.735 | 0.701 / 0.666 / 0.870 | 17.29 / 17.52 / 19.17 | 406 | 4.7 / 5.9 % |
| standing 2, list on | 0.013 / 0.015 / 0.017 | 0.175 / 0.184 / 0.201 | 16.07 / 16.30 / 17.86 | 417 | 1.7 / 1.9 % |
| walk 2, list off | 0.747 / 1.100 / 2.076 | 1.068 / 1.334 / 2.309 | 21.67 / 21.63 / 27.31 | 369 | 9.5 / 7.9 % |
| walk 2, list on | 0.411 / 0.625 / 1.167 | 0.723 / 0.854 / 1.390 | 20.87 / 20.78 / 25.50 | 382 | 8.9 / 13.9 % |
| standing 3, list off | 0.531 / 0.547 / 0.733 | 0.692 / 0.520 / 0.812 | 17.12 / 17.36 / 18.84 | 404 | 4.2 / 7.6 % |
| standing 3, list on | 0.013 / 0.015 / 0.019 | 0.177 / 0.185 / 0.213 | 16.11 / 16.38 / 17.77 | 418 | 6.1 / 3.2 % |
| standing 4, list off | 0.539 / 0.550 / 0.734 | 0.703 / 0.694 / 0.861 | 17.27 / 17.55 / 19.12 | 401 | 3.6 / 6.5 % |
| standing 4, list on | 0.013 / 0.014 / 0.017 | 0.178 / 0.194 / 0.329 | 16.36 / 16.54 / 18.10 | 416 | 7.5 / 3.0 % |

**Against the criterion above, clause by clause.** Standing, the three quiet pairs of this binary
(2, 3 and 4): the `deform` zone's median down 97, 97 and 98 %; the `motion` zones' down 75, 74 and
75 %; the median span down 1.22, 1.01 and 0.91 ms, 1.05 ms at the mean; the board up 2.6, 3.6 and
3.9 %. R295's quiet standing pair (1.09 ms, 2.9 %) is a fourth. Walking, the three quiet pairs are
R295's two and this binary's first, so **the walk's pairs span two binaries** (each pair is flown
within one, so a pair's difference is still the list's alone): the `deform` zone's median down 61,
28 and 45 %; the `motion` zones' down 50, 22 and 34 %; the median span down 1.08, 0.38 and 0.31 ms,
0.59 ms at the mean; the board up 4.0, 1.3 and 3.3 %. The two pairs left out agree with the rest (a
standing pair 0.94 ms and a walk pair 0.80 ms of median span). Every clause holds with three quiet
pairs a pose, so **the default's commit went onto batch 84's stack**, and every pool case of the
suites meets the list from that gate on. Still owed: the list's side's labelled capture (below).
**The meadow's counts** (2026-12-03, 01:13; the cooked ribbon sward of G255, `--terrain-far 0`, at
the owner's settings, the meadow's 6 s path resampled to 240 frames, the census's second pass;
R295's `msvc-release` engine-view, the list on). Summed over the 240 counted frames, the drawn
runs held 9,982,702 entries, 41,595 a frame: **28 rigid, and every other entry placed** — the
field's blades 9,769,868 (97.9 %), swaying trees 177,968, terrain 34,838, none at rest (the far
field's rest rule has no far field here). The casters' run held 348,236 (1,451 a frame), every
one placed: terrain 32,684 and trees 315,552. So on the meadow **the list dispatches the same
groups the runs do**, to within 28 in ten million: what it saves on the forest it cannot save
here, and what it adds (the allocator's list writes and one more dependent read before a group's
pair) is all it does. The placed entries' clusters: 84.1 % of 49 to 64 vertices, 7.6 % of 33 to
48, 4.1 % of 17 to 32, 4.3 % of 16 or fewer, none over 64 (the terrain's 34,838 unknown to the CPU's
scene, as on the forest). The same flight and one with the list off read the `deform` zone's
median at 0.085 and 0.083 ms and the `motion` zones' at 0.291 and 0.293 ms — 720 frames a side,
others at 43 to 100 % of the CPU at the flights' ends, so a sighting and not a pair: on this
scene the pools cost a tenth of the forest's either way. The list-off flight was flown without
`--log info` and its census lines were not printed; a second list-off flight with them (03:55, others
at 75 % of the CPU) counted the same casters' run, 348,236, and drawn runs of 9,981,265 entries,
the same 28 rigid and none at rest, the field's blades 1,437 fewer (9,768,431, all of 49 to 64
vertices): the cut's own difference along the path, since the census counts the runs, which the
switch does not change.
**A labelled capture of the list's off side** (2026-12-03, 02:00; the forest staging standing at
the lake, the owner's settings, R295's `msvc-release` engine-view naming
`renderer.deform.dense=false`, under Nsight Systems through `tools/gpu-pass-metrics.ps1 record`,
30 s from 200 s in; the machine at 13 to 26 % CPU at the flight's ends, 29 GB free, beside other
work, and not behind the quiet gate). Read by starts, 1,683 frames of 17.84 ms on the card:

| zone | ms a frame | SM issue % (p10-p90) | warps in flight % (p10-p90) | SMs active % | DRAM read / write % |
|---|---|---|---|---|---|
| `deform` | 0.56 | 9 (8-15) | 36 (30-40), all compute | 96 | 2 / 1 |
| `motion pool` | 0.56 | 9 (7-9) | 35 (26-36), all compute | 96 | 1 / 1 |
| `motion` | 0.13 | 16 (14-17) | 40 (32-45) | 88 | 16 / 12 |

The board drew 400 W at the median over the measured frames (394 to 460, 605 samples). So with
the list off the two pool dispatches hold every SM with a third of the warp slots filled and
issue one cycle in eleven, while the memory is idle: the groups spend their time waiting on the
dependent reads before a vertex, which is what the table at the head of the page says a rigid
entry's group does and leaves. The list's side was not captured: its record would have ended
after the time this row had (the tool's reduction of the board's power over a standing flight's
frame windows took 46 minutes on the CPU after the flight), and it is still owed (the pairs
are flown, below).
**What the list costs resident**, on or off: `deform_slots` carries the four lists in either
state (above), 4 bytes for every entry of the whole visible list and 64 for the headers: 8.1 MiB
on the forest staging's walk. Moving the default keeps nothing more. Taking the list out would
give it back.

## The group's width

Roadmap R303, 2026-12-02. The census above found the placed entries' clusters at 49 to 64
vertices on the forest's walk and none wider, so a group of 128 threads left at least half of its
threads with no vertex for nearly every entry it ran. **The pass's group is now 64 threads**:
`k_deform_group` in `deform.slang`, the `numthreads` of both entry points (`deform_main`, which the
motion pool runs too, and `deform_cache_main`) and the stride of every per-vertex loop.
`deform_trail.slang` includes `deform.slang`, so the trail's pass went to 64 with it.

**What a cluster wider than the group does.** The builders cap a cluster at 64 vertices by
default (`geometry::ClusterLodOptions::max_vertices`), and every builder of the engine's own
meshes takes that default: the scene's meshes, the terrain's tiles and rings, the far forest's
cards. But the cap is an option, 1 to 255 (the local indices are bytes), and a content build may
ask for more (`engine-content build --max-vertices`, a manifest's `max_vertices`, the scene's
`ClusterLodOptions`), so a wider cluster can reach the pool. It is walked in steps of the group,
as a cluster wider than 128 always was: the loop is `for (i = lane; i < vertex_count; i +=
k_deform_group)`, and since no thread reads another's vertex and no stage uses a subgroup or
shared memory, the bytes are the same at any width. A cluster of 65 to 128 vertices takes two
steps where it took one, which is what such a build pays.

**It is a measurement constant**: `DEFORM_GROUP_THREADS`, defined before the source is included,
compiles the pass at another width. The test module `deform_group128.slang` is the pass at the
128 it had before, and the case `deform: the pool pass writes the same bytes at a group of 64 and
of 128` (`domain/gfx/tests/deform_tests.cpp`) runs both modules over one cut built with clusters
of up to 255 vertices — so its widest cluster is wider than either group — through every
per-vertex loop of `deform_main` but the live water's (the procedural chain with the wave, a
terrain level with no table, a water body with no surface, a tree and a field with no motion),
each after a sentinel fill: every block of the cut must be written, nothing past it, and the two
modules' pool and normal-pool words must be the same. The live water's loop and
`deform_cache_main`'s stride by the same constant, but **no case holds either stride**: the live
water's case runs the shipped width over clusters of at most 64 vertices, and nothing dispatches
`deform_cache_main` over a cluster wider than 64, so a 128 left in either would pass every case.
Owed: a live-water stage and a `deform_cache_main` dispatch over the wide mesh, their bytes
compared at 64 and 128. The renderer's case
(`deform_dense_tests.cpp`) holds the pools' bytes with the dense list on and off at the new width.

**Three standing pairs on the forest** (2026-12-03, 01:28 to 01:55, the forest staging's lake
pose held 150 s and resampled to 240 frames, three times after 60 warm-up frames: 720 frames a
side; the owner's settings as in the pairs above; `renderer.deform.dense=true` on both sides,
since the group matters only for the entries the pass runs; interleaved, 128 first). The 128 side
is main's `msvc-release` engine-view of 2026-12-02, the 64 side this change's, both copied out
beside each other with one derived-data root. **Not quiet**: other agents' processes took 22 to
47 % of the CPU at a flight's start or end and the harness's own field read busy on every side
(`--wait-quiet 20`); free physical memory stood at 30.0 to 30.9 GB and the card's at 25.1 to 25.3
GB before every load. Board power as above.

| Standing (ms; median / mean / p95) | deform | motion pool | motion (both zones) | frame (GPU span) | board W |
|---|---|---|---|---|---|
| pair 1, group 128 | 0.017 / 0.020 / 0.019 | 0.020 / 0.026 / 0.025 | 0.189 / 0.214 / 0.400 | 17.46 / 17.62 / 19.87 | 408 |
| pair 1, group 64 | 0.015 / 0.018 / 0.022 | 0.010 / 0.014 / 0.013 | 0.182 / 0.205 / 0.390 | 17.97 / 18.05 / 20.03 | 401 |
| pair 2, group 128 | 0.018 / 0.023 / 0.025 | 0.021 / 0.045 / 0.233 | 0.191 / 0.227 / 0.437 | 17.99 / 18.22 / 20.52 | 395 |
| pair 2, group 64 | 0.014 / 0.015 / 0.016 | 0.009 / 0.012 / 0.012 | 0.178 / 0.198 / 0.344 | 17.37 / 17.73 / 21.02 | 406 |
| pair 3, group 128 | 0.017 / 0.019 / 0.020 | 0.019 / 0.023 / 0.025 | 0.192 / 0.213 / 0.391 | 17.77 / 17.91 / 19.84 | 395 |
| pair 3, group 64 | 0.014 / 0.016 / 0.017 | 0.010 / 0.012 / 0.013 | 0.178 / 0.197 / 0.344 | 17.48 / 17.63 / 19.61 | 407 |

**The zones held still and moved together**: the deform zone's median fell from 0.017–0.018 to
0.014–0.015 ms (16 to 21 %) and the motion pool's from 0.019–0.021 to 0.009–0.010 ms (about half)
in every pair; on each side the deform zone's three medians lie within a thousandth of a
millisecond of each other and the motion pool's within two (0.019 to 0.021 at 128, 0.009 to 0.010
at 64). At
the lake nearly nothing deforms (the standing pair above), so that is about 0.013 ms a frame, far
under the frame's own spread: the span's median moved +0.51, −0.62 and −0.29 ms and the board
−8, +11 and +12 W, both inside what single flights of one binary differ by. The standing pose
says the group of 64 costs less for the same work and nothing else; the walk, where a fifth of the
drawn entries deform, is where it could show in the frame.

**What the driver made of it** (`ENGINE_PIPELINE_STATISTICS=1`, one short flight of each binary on
the grove, 2026-12-03): `deform_main` holds 56 registers a thread at either width and the same
116,096-byte binary; its shared memory, which the source never declares (the driver's own; 36
bytes a thread, worked out as 2,304 / 64, not read), is 2,304 bytes a group at 64 against 4,608 at
128, the same a thread. So
the group's width changes how many threads a group occupies and nothing the driver compiled a
thread. The module's compile (`deform.cost`, one compile of this change's, stored by the shader
cache and read again by a later build's hit, 2026-12-03) is 333 MB and 2.8 s at 64, and
`deform_group128`'s, the same source at 128 in the same build, 333 MB and 3.0 s; main's `deform`
read 333 MB and 2.0 s after the live waterline's change of 2026-12-01
([live-waterline-grounding](live-waterline-grounding.md)): the same peak, the seconds within
slangc's own spread on a busy machine.

**Owed** (2026-12-03): the walk pair; a labelled capture a side (issue and warp slots by zone); the
meadow's vertex census (flown, but without `--log info`, so its counts were not read) and a skinned
scene's; and the two strides no case holds, a live-water stage and a `deform_cache_main` dispatch
over the wide mesh with their bytes compared at 64 and 128.
