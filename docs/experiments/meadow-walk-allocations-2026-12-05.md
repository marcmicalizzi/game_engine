# Allocations in the frame loop on a meadow walk (F28, 2026-12-05)

Roadmap F28: G236's and G249's measures of `content/test-scenes/meadow` saw a walk's frames allocate
(177 to 181 engine allocations in 62 to 67 frames of a flight, 2026-11-28 to 2026-11-30). This page tells
the frames a tile or a patch arrived in (a load-in, which the steady-state rule leaves out) from a
per-frame path that allocates, by the frames' own records; names each site from a debug build's
stacks; and says what was mended and what is left as roadmap F41.
[renderer](../subsystems/renderer.md#the-frame-loop-allocates-nothing) has the rule.

## The flights

The meadow as G237 cooked it (`<local>/sward/g237-meadow`, the dense tall fescue in four density
classes on 16 m tiles in rings of 2, 4 and 6), every root named, a derived-data root of the
flight's own; `--terrain-far 0 --time-rate 0 --time-of-day 15`, the owner's settings at 1920x1080
(`--raster rt --shadows rt`, the bounce with its guide and memory, the accumulation, micromaps,
flora motion). The path is a walker's eye 1.7 m over the ground of the meadow's own heightfield,
along the trail from z = -30 to z = 30 at 1.4 m/s (43.6 s, 1,309 frames at 30 fps), looking 10 m
ahead, flown three times by the benchmark (`--benchmark`), the world starting over each time. The
machine was not quiet: others' CPU at 100 % by the harness's field; the counts are counts.

- **Released binary** (main at `027a6190`, the gate's `msvc-release` copied out): 203 allocations
  in 89 frames and 29 device buffers in 5. The first flight 200 in 88 frames; the second 3, in one
  frame (160); the third none.
- **Debug binary** (`msvc-debug` at `b224cabe`, 640x360, the same path): 202 allocations, the first
  flight 199, the second 3 in frame 160. Each allocating frame printed its sites (16 return
  addresses each), symbolized against the binary's own debug information with `llvm-symbolizer`.

## Arrival or per-frame path, by the record

A frame is an **arrival** when its record says something arrived in it: the world built a
placements tile (`world.tiles_built`) or wrote table slots (`world.slots_written`), the instance
table copied slots for a hand-over (`table_slots`), or the ground's rebuild swapped chunks in or out
(`terrain.chunks_built`, `terrain.chunks_dropped`). Every other allocating frame is a per-frame
path's. Never the frame's number: the stack and the record are the same frame's.

| Site (symbolized, the debug flight) | Allocations | Frames | Arrival? | Shape |
|---|---:|---:|---|---|
| `world::TileRing::update`: `tracked_` reserved to the tiles in reach (`tile_ring.cpp:170`), `importance_` assigned (`:189`), `sim::TierAssignment`'s `scores_` and `bands_` resized (`tiers.cpp:89`) | 24 | 18 | **no** in 15 of them (the first flight's frames 7, 10, 22, 138 ... 1023 set no field) | grows to the walk's high-water mark one tile at a time (an exact reserve each time the tracked set is larger); none in the second flight |
| `GpuScene::admit_tail_blocks`: `tail_kept_` and `tail_admit_` assigned (`gpu_scene.cpp:1431`, `:1497`) | 81 | 68 | yes (a hand-over) | the same: an exact `assign` each time a hand-over names more blocks; F37's reserve by the declared blocks missed these two |
| `world::PlacementTiles` collecting and splitting a built tile (`placement_tiles.cpp:1569`–`1571`, `handoff_cells.cpp:187`, `make_runs`), and `ViewWorld::hand_over` handing it on (`world_view.cpp:179`) | 92 | 11 | yes (a patch) | per arrival; the second flight's three are here (frame 160) |
| `TerrainTileSet::change_tiles`'s `changes_.push_back` (`terrain_tiles.cpp:918`) | 1 | 1 | yes (frame 12) | **F29's**: two lists swapped by `prepare`, a reserve in neither |
| the rest (the instance table's room in `begin_frame`, a retired buffer's list, `GpuScene::fit_tables` at frame 237) | 4 | 3 | yes | arrivals |

Every frame with no field set that allocated is the ring's: 15 frames, holding 21 of its 24 allocations.
So on this walk **the per-frame path that allocates is the world ring's own lists**, in the first
flight only, and **the steady state holds** but for one arrival frame of the second flight. The
known site of F29's shape cost one allocation here: the build fills the frame's list with the
first fill and clears it, the first `prepare` hands that list to the worker, and the frame is left
the other, empty, which the next change grows. On a longer walk, or one whose worker lags several
hand-overs, it grows again whenever the frame's list is the smaller one.

## The mend

`TerrainTileSet::build` reserves the held tiles, `set_tiles`' scratch and both change lists from
the most tiles the world's ring can hold (`ring_reach_tiles`, the count a level's slots were
already sized by, for the outermost ring): the held map and a change list twice that, since one
hand-over can let every held tile go and take as many in and names what entered before what left.
A change list at its reserve (hand-overs that came while the worker still had the last rebuild) is
compacted in place, a tile keeping its first place and its last ring, which is all a rebuild reads,
in one linear pass through a tile-to-place map reserved beside it (`compact_tile_changes`); a list
still full after that grows, with one warning. On the meadow that is 177 tiles: two change lists
and the held map of 354 entries each, under 20 kB, about what the lists reached before. The bound
is one observer's at weight 1 under the ring's default caps, which is what the world hands the
ground; several observers, or two teleports within one rebuild's lag, can pass it.

Held by `world tiles: no hand-over grows a list on the frame's thread` (renderer, no device): a walk
across 20 tiles whose worker takes the changes every third hand-over, then 200 hand-overs of a
camera going back and forth with no rebuild (3,612 changes against a first fill of 112, past the
reserve), allocate nothing on the frame's side, and the rebuild that takes them draws what a whole
build draws. With the change lists' reserve taken out it fails by its counts: 8 allocations on the
walk's frame side and 2 in the hand-overs with no rebuild. The same case hands the whole set every
frame (`set_tiles`, the path `engine-view --terrain-tiles` takes with no world) through a walk, a
jump of 20 tiles and 200 hand-overs with no rebuild, on a set of its own, and holds that path's
scratch and held map at zero too: with their two reserves taken out it counts 4 allocations there
(and 3 at the hand-overs' jump). That case is what holds the reserve.

`frame loop: a walk over a sward on the world's tiles allocates only as tiles arrive`
(`engine_view.frame_loop`) holds something else: the rule this page classified by, that on such a
walk only a frame something arrived in may allocate. A sward scattered over the world's tiles
(`--terrain-tiles`, a millimetre provider), a walk at 1.4 m/s across three 16 m tiles flown twice;
in the second flight no frame that is not an arrival by its record allocates or makes a buffer, and
at least half the frames are not arrivals (60 of 96 on the RTX 5090). It would pass without the mend
(read from the debug flight's stacks, not run): the one allocation the reserve removed fell on an
arrival frame. The placements are built
inside the frame's update (`world.placements.max_builds=0`) and an offscreen frame waits for the
ground's rebuild, so no worker decides which frame a tile lands in.

## Not mended here (F41)

The world ring's lists and the tail admission's two byte lists are not two lists taking turns:
each grows to what the walk reached, one exact reserve at a time, and the first allocates on frames
where nothing arrived. Both have a bound the scene declares (the ring's tiles in reach; the blocks
`declare_dynamic_tiles` names), and roadmap F41 is to reserve them from it, as F37 did for the
hand-over's other lists, and then to hold the first flight's non-arrival frames at zero too.

## F41 (2026-12-06)

The three places F28 left, sorted by the rule ([renderer](../subsystems/renderer.md#the-frame-loop-allocates-nothing)):
a **per-frame path** runs on frames where nothing arrived, or grows a list a little at each
hand-over to what the walk happens to reach, and is mended by a reserve from a bound the scene
declares; a **load-in** is one allocation of a size the arrival itself sets, and is outside the rule.
The counts are the debug flight's stacks above (202).

| Place | Allocations | Kind | What was done |
|---|---:|---|---|
| `world::TileRing::update` (tracked tiles, importance, the tiers' scores and bands) | 24 | per-frame path: 21 of them on frames with nothing arrived | reserved at `configure` from the ring's own parameters ([world](../subsystems/world.md), "The ring's lists are reserved at configure") |
| `GpuScene::admit_tail_blocks` (`tail_kept_`, `tail_admit_`) | 81 | per-frame path: an exact `assign` each time a hand-over names more blocks than any before | reserved in `declare_dynamic_tiles` by the declared blocks, with the admission's candidates, their first places and their order (about 42 B a declared block); `tail_block_meshes_`, a mesh a changed block's tree, is bounded by the instances and reserved nowhere (F43) |
| `world::PlacementTiles::collect` (a built tile's instances, tags and forms into its block) and `build_due` | 43 | `collect`'s: load-ins, the tile's own instances on the frame it is collected; `build_due`'s `ranks_` and `emptied_`: member lists grown to the walk's high-water mark, on arrival frames (a per-frame path); the 43 were not split between the two by stack | `collect`'s: none, outside the rule; `build_due`'s: **not mended here** (F43) |
| `world::PlacementTiles::split_near` (a tile's hand-off cells) | 45 | per-frame path on arrival frames: six member scratch lists (`split_cell_`, `split_counts_`, `split_before_`, `split_instances_`, `split_tags_`, `split_sources_`) are resized to the tile's instance count and reused across tiles, so they grow, by half again or straight to the count, at each arrival larger than any before, to what the walk reached; only the set's own cells are the tile's | **not mended here** (F43) |
| `PlacementTiles::make_runs` into `runs_`, `ViewWorld::hand_over` into `blocks_` | 4 | per-frame path: the runs a commit hands over grow past `create`'s reserve of a run a tile when hand-off cells add runs | **not mended here** (F43): the bound is declared (`most_hand_over_blocks`), and a case can hold it, since `end_update` commits when only a hand-off cell moved and nothing is due, and that commit reaches `make_runs` with no build beside it |
| the instance table's room, a retired buffer, `fit_tables`, F28's change list | 5 | arrivals (F28's mended) | none |

**The flights.** The same trail as above, three flights, 1920x1080, `msvc-release`, the owner's
settings with `--terrain-far 0 --time-of-day 15 --time-rate 0`, read by each frame's own record
(an arrival is a frame whose record counts a built tile, written slots, table slots or a terrain
chunk built or dropped; 273 of each flight's 1309 frames):

| Build | First flight | Second | Third | Frames with nothing arrived that allocate | Machine |
|---|---|---|---|---|---|
| before (the gated tree) | 203 allocations in 90 frames, 30 buffers in 6 | 3 in 1 (frame 160) | 0 | 17 frames, 23 allocations | other jobs at 100 % of the CPU |
| after | 94 in 13 frames, 29 buffers in 5 | 3 in 1 (frame 160) | 0 | 2 frames, 1 allocation each (7 and 162) | 2.0 GB physical free, other jobs at 41 to 73 % |

The two left are not the ring's or the tail's: each also creates three device buffers, and both
were among the 17 before. **Frame 162 is the ray-tracing chain's capacity step** (2026-12-07, F43: inferred not to be: the visible list's runs grown by `step_runs`, [below](#f43-2026-12-07)): its record's
`rt_capacity` moves from 188,416 to 212,992 (`rt_built_capacity` follows at 163), two frames after
the arrival at 160, since the step is chosen from a read-back two frames late, and its three
buffers were made on the frame's thread (frame 26's step, which went through the worker, made
none), by a path not known. **Frame 7's cause is not known**: it is a frame before an
arrival (8), and the same walk in a debug build at 640x360 made the same three buffers and two
allocations at frame 12, an arrival (93 allocations in 11 frames of its first flight, all
arrivals). Neither is an arrival in the record, and where they land moves with timing, so the 17 to
2 frames moves with the machine and the build as well as with the change (F43).

The cases, each taken out by hand and run, then put back and run: the ring's case failed with 7
allocations budgeted and 7 unlimited and passes with none (157 tracked tiles at most, against 305
and 289 reserved); the tail's failed with 19 with the two byte lists' reserves out and passes with
no allocation and no buffer. Its counted commits first kept every block but the newest, so the
other three lists held one entry and the case could not see their reserves (taken out, it still
passed): since 2026-12-07 every counted commit moves every palm by its transform, which a tree's
key holds, so every block changes, and with those three reserves out it failed with 9.
`engine_view.frame_loop`'s walk asserted the first flight's frames with nothing arrived at zero on
2026-12-06 (taken out: 1 allocation there) and passed three `msvc-release` runs that way (4 allocations
and 1 buffer in its first flight, all on 36 arrival frames of 96); it now **reports them and does
not assert them**, because the renderer's own first-flight growth (the chain's step above; 2026-12-07, F43: inferred to be the visible list's runs grown by `step_runs`, [below](#f43-2026-12-07)) is not
an arrival in its record and lands by timing, and holds its second flight at zero as before. The
ring's lists are held by the world's case.

## F43 (2026-12-07)

What F41 left, each a per-frame path given a reserve from a bound the scene or the host declares,
or said to have none. The rule is F41's: a reserve is taken from a declared bound, never from what
a walk reached.

| Place | Bound | What was done |
|---|---|---|
| `PlacementTiles::runs_` and engine-view's `ViewWorld::blocks_` | the host's declared blocks, `most_hand_over_blocks` (moved from engine-view into the world, unchanged) | reserved by `declare_hand_over_blocks` and in `ViewWorld::create`, the same count the renderer is declared: a `TileRange` and a `DynamicBlock` a declared block (their bytes not worked here). The bound adds the activations' 8 where the ring's own bound uses its 16 deactivations; the ring's slack covers the difference today, and the bound rests on it |
| the commit's `ranks_` (`build_due`, `admit`, `start_job`) and `emptied_` | the tiles held, at most the ring's `reserved_tiles()` (F41's square, under its assumptions) | `ranks_`, `emptied_` and `admit_meshes`' `waiting_` reserved at `set_ring`: 56 bytes a reserved tile (two 24-byte ranks and a key; computed, not measured), 6.5 kB at the case's 116, growing with the square of the ring's radius in tiles, which no scene caps; `waiting_` is held by no case |
| `split_near`'s `split_counts_` | `k_max_block_cells` (4,096), whatever placed the tile | reserved at `create` when the cells are on (16 kB) |
| `split_near`'s other five | a tile's instances, which only a finite entry declares (`StreamedPlacements::tile_instances`) | reserved at `create` to the most one tile holds, about 133 bytes an instance (a 120-byte `SceneInstance`, a tag and three words; computed) a consumer, resident while the cells are on: 0 on the meadow, which has no finite entry, 272 kB at the case's 2,048, and no cap but what a scene declares; **the sward declares none**, so on the meadow these five still grow on an arrival larger than any before: what would declare one is the generator's own most a tile, which `scene_gen` does not ask for (F45) |
| `GpuScene::tail_block_meshes_` | the tail's instances (the instance capacity less the scene's own) | reserved in `reserve_shift_lists`, 4 bytes a slot (3 MB at a forest's 750,000; computed) |

**The first commit that keeps a block** made no allocation of its own when its commit was trapped
by count in a debug build (the tail case, both its old warm-up and its new one): the one F41 saw
was in a warm-up the case no longer has. A commit that first poses twelve swaying palms makes the
trees' posing pool (`FloraPoser::recut`, 78 allocations, once): a pool made the first time it pays.

The cases, each with its reserve taken out by hand, built and run, then put back with git, rebuilt
and run again (debug build, 2026-12-07): `handoff cells: a walk among the cells hands more runs and
grows none past the declared` (an eye 120 m among nine tiles' cells with no build: 9 runs to 51,
1,139 declared) made 5 allocations with the runs' reserve out and none with it;
`handoff cells: a walk's builds grow no list past what the ring and the scene declare` (a world
walked 100 m, budgeted, by a sparse consumer and one declaring its count a tile) read the ranks
0 to 19, the emptied tiles 0 to 4, the runs 0 to 63 and the declared tiles' split lists 0 to 2,048
with their reserves out, and no list moved with them (116 ranks reserved, 31 tiles held at most);
`tail budget: more blocks than any commit before grow no list past the declared tiles`, whose
warm-up now changes at most six palms a commit so its counted commits pass it, made 2 allocations
with `tail_block_meshes_`'s reserve out and none with it. Engine-view's blocks follow the runs one
for one and have no case of their own.

**The first flight's two frames with nothing arrived are the visible list's runs growing**, not
the ray-tracing chain's step. A debug flight of the same walk at this row's tip, with the frame's
allocation sites printed by the debug build's own report (its output and the symbolized stacks are kept with the row's records, not committed), had one such frame (152; 93 allocations in 13 frames and 29 buffers in 5
in its first flight, all others arrivals, and none in its second and third) and named it:
`SceneRenderer::step_runs`, then `resize_runs` and `GpuScene::fit_runs`, the runs laid out again
because their own policy (an `RtCapacity` of its own) grew them from what the frame drew, with no
run dropped. Its three buffers are the new visible list and the deformed-vertex pool's per-entry
blocks and slots, and its one allocation is the list `resize_runs` makes for the old buffers it retires. That frame is the one seen directly. F41's release frames 7 and 162 are **inferred** to be the same step from their records' signature (one allocation, three buffers, nothing arrived), not shown: the pool pass's GPU time `deform_alloc` moves on both and `rt_capacity` also steps at 162, and a ray-tracing step through the worker made no buffer at frame 26. The record has no
field for the runs' capacity, and this row adds none.

Moving that step is a line in `step_runs`, which is not this row's to write, so the first flight
stays reported. The design (F45): a growth the policy asks for with no run dropped is headroom, not
need, so it may wait, for at most a window of frames, for a frame whose own count is already above
zero when the step is reached (an arrival's frame), and is taken at the window's end if none comes;
a frame that drops runs grows at once, as it does today. The count is the frame thread's allocation count read at `step_runs` in `begin_frame` against its value at the frame's start: engine-view's world update and hand-over run in the flythrough's `before_frame` hook, before `begin_frame`, so an arrival's frame has counted before the step is asked. The window is not chosen; the policy's own `slope_frames` is the candidate (F45 took that less the read-back's two frames, 2026-12-11, [F45](#f45-2026-12-11)). A frame inside it whose runs would not fit drops them, which loses their clusters from that one frame's picture and grows at once; today's growth, read back two frames late, allows the same, so a deferral costs at most one more such frame in a window, and the case that asserts the first flight must count drops as well. No arrival waits, since an arrival is what takes the step. The list of retired buffers becomes a member reserved at four. That part is the renderer's (`scene_renderer_runs.cpp`); the sward's bound, the generator's own most a tile, is `scene_gen`'s and `domain/flora`'s, and the two may be taken apart.

**The walk flown before and after** (release, 1920x1080, the trail, settings and derived-data root
of F41's flights, offscreen, 2026-12-07 at 23:29 and 23:32; each waited behind another row's device
tests for the lock, then flew with 21 to 22 GB physical free and other jobs at 34 and 40 % of the
CPU): the gated tree made 97 allocations in 14 frames and 29 buffers in 5 in its first flight, this
row's 93 in 14 and 29 in 5; both made none in their second and third. The frames with nothing
arrived that allocate were frame 152 before and frames 1 and 152 after, each the runs' step (one
allocation, three buffers), landing by timing. The four fewer are the runs and engine-view's blocks of them, four on F41's count; the split lists' reserve takes nothing on the meadow; and since the runs' step landed once before and twice after, the figure moves by about one with timing. The debug flight of the same tip (93 allocations in 13 frames, its step once) named every site of its own 93: 45 in `split_near`, the sward's five lists, which no bound declares; 42 in `collect`, a tile's
own instances on the frame it is collected, outside the rule; 2 the runs' steps' retired lists (its second step at frame 12, an arrival's frame); 3 the
tables' room growing on an arrival (`TableRoom`, `fit_tables`); and 1 a job's slots in `start_job`. All 45 of `split_near`'s came through `finalize`, a built tile finished on the frame's thread; the stacks do not tell which of the five lists grew, nor a load-in from a later arrival, so whether some are the hand-off cells' own pushes at load-in is not known.

## F45 (2026-12-11)

Part (a) of F45, written in batch 92's day stage and built and flown that night: the runs' step that
F43 named moved to a frame that allocates anyway, when one comes inside the window. Part (b), the
sward's declared most instances a tile, is not taken up here.

**The walk flown before and after** (the night of 2026-12-11, 23:45 to 23:47; release, the g237
meadow and its derived-data root, `--terrain-far 0`, 1920x1080, `--raster rt --shadows rt`, the
bounce with guide and memory, accumulation, micromaps, the sward's motion, the hour 15 held, a
reconstruction of F28's trail along x = 0 from z -30 to 30 at 1.4 m/s, two flights of 1,287 frames
after 12 of warm-up; one flight each, offscreen, under the GPU lock). The figures are counts, not
times; the card was idle when each started (0 %, 17 to 19 W, 5.5 of 32.6 GB used) and 29 to 30 GB
of physical memory were free; other rows were building. Binaries: the base is batch 91's gated
`engine-view`, the tip this branch's `msvc-release` build.

| flight | first flight: allocations, buffers (frames) | nothing arrived, made something | second flight | runs: `deferred`, `deferred_late` | `drop_frames`, `drops_total`, `redraws` |
|---|---|---|---|---|---|
| base | 107, 29 (10) | frame 497: 1 allocation, 3 buffers | 3, 0 (1) | (no keys) | 0, 0, 0 |
| tip | 105, 29 (10) | frame 499: 0 allocations, 3 buffers | 3, 0 (1) | 2, 2 | 0, 0, 0 |
| tip, `renderer.rt.slope_frames=0` | 105, 26 (9) | none | 3, 0 (1) | 0, 0 | 0, 0, 0 |

Each flight had 155 arrival frames of 1,287. **The step the base took at frame 497 the tip asked on
the same frame, found no busy frame in its two, and took at 499**: both of the tip's waiting steps
ran their window out (`deferred_late` 2 of `deferred` 2) and none joined a busy frame. What moved is
the retired list: the step makes its three buffers and no allocation now. No flight dropped a pair
(the worst frame's drops are bounded by `drops_total`, 0 on both), and the tip took no step more
than the base (both ended at 786,432 entries). The window-0 flight is not a pair with the base: the
tunable that gives a window of 0 also takes the projection out of the runs' and the chain's growth,
and that flight's runs stepped elsewhere (ending at 196,608) and none of its steps landed on a frame
with nothing arrived. So on this walk **the rule held the picture and cost nothing, and did not
move the step off a quiet frame**: an arrival here is about one frame in eight, and a window of two
frames, the most that keeps every waiting frame inside the projection, often reaches none. A
step that must never land on a quiet frame needs either a busy frame made for it (the step done
beside the next hand-over, which is need waiting for arrivals) or the step's buffers made off the
frame's thread as the ray-tracing chain's are through its worker; neither is this row's.

**The rule** (`StepDeferral`, `systems/renderer`'s `rt_capacity.h`; [renderer](../subsystems/renderer.md#the-frame-loop-allocates-nothing)).
A step the runs' policy asks for with no run dropped, a growth or a shrink, is headroom, not need,
and waits for a **busy** frame: one whose host turn and `begin_frame` have counted an allocation or a
device buffer on the frame's thread since the last submission ended (the flight's own count, less
its bookkeeping), or one whose tables a hand-over left to write, which its record names an arrival
(`table_slots`). It waits at most a window of frames and is taken at the window's end otherwise; a
frame read back with a drop takes it at once, as before. The list of buffers a lay-out retires is a
member reserved at four, which was the step's one allocation in F43's debug stacks.

**Why a busy frame and not only an allocating one.** The design F43 wrote took the count alone. By
F41's flights the reserves of F37, F41 and F43 left few arrival frames allocating at all (the
frame-loop case's first flight: 4 allocations on 36 arrival frames of 96), so a step waiting for an
allocating frame would mostly run out its window and land on a frame with nothing arrived. A frame
with tables to write is an arrival in its record by the same test the frame-loop case uses, so it
may take the step whatever it counted.

**The window is what the policy's projection still covers: two frames** (`StepDeferral::window_for`,
`slope_frames` less the frames the read-back is late; the coordinator's decision on the second
read). A growth is asked when the demand projected `slope_frames` (4, `renderer.rt.slope_frames`)
frames past the frame read back (`RtCapacity::ahead`) passes four fifths of the runs (half the 50 %
headroom). With a steady rise of r a frame and two frames in flight, the look at frame R is taken in
the `begin_frame` of frame R + 2; the look at R - 1 did not ask, so w(R-1) + 4r = w(R+3) is under
four fifths, and that bounds the frames up to R + 3 and no further. A wait of W keeps frames R + 2
to R + 1 + W at the old runs, so W = 4 - 2 = 2 keeps every waiting frame inside the bound. The day
stage's window of four (the projection itself) left two waiting frames past it: R + 4 overfills on a
steady rise above a fifth of the runs a frame and R + 5 above a tenth, and a frame drawn in flight
that overfills loses pairs from its picture (counted in `drops_total`, but lost). A deferral never
trades a picture for a hitch, so the window is the largest at which none is lost on a steady rise;
a jump (an arrival's) drops at any window, as it does today. Derived in code from the policy's
constant and the frames in flight, so `renderer.rt.slope_frames=0` (or 2) gives the rule before.
**A shrink waits too**, for the same three buffers: while it waits the policy still judges a rising
demand against the larger runs, so a shrink can land at a fit computed up to two frames before; a
drop in those frames regrows at once.

**The frame-loop case.** `engine_view.frame_loop`'s walk over a sward now holds its first flight's
frames with nothing arrived at zero, and holds that no frame reached the picture with a pair dropped.
**At that case's size the runs cannot step** (the night of 2026-12-11, `msvc-debug` on the RTX 5090):
its runs ended at 36,864 entries, the pair stride, under the policy's one step of 65,536, which is the
least the policy lays out while the stride is the most, so it passes on the base too, as F41's three
runs did on 2026-12-06. The coordinator asked for a case that makes the runs step and fails on the
base; the same walk with five times the sward's scatters, the cascaded maps and windows of 24 frames
still ended at the stride, 49,152 entries, and stepped nothing, so no configuration the case's
harness exposes steps the runs at its 160x96 size, and that case was taken out after its one build
cycle. The runs' step is held by the CPU case of `StepDeferral` and by this walk's flights.
