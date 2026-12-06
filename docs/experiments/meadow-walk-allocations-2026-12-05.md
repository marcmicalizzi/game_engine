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
