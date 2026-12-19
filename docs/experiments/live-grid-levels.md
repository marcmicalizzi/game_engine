# A live grid body's levels fit to its state

Roadmap W241, 2026-12-16. **Status: the measurement designed whole and its scene committed; the two
forms weighed by arithmetic and one chosen; its rule written on the CPU with its cases
(`systems/water/live_levels.h`); the pass that runs it on the card and its switch designed, not
written. The rule compiled and its six cases pass (2026-12-18); nothing on this page has been
flown yet.**

## The question

Since W226 a live grid body is built at one level (`PlacementMesh::finest_only`;
[scene_gen](../subsystems/scene_gen.md#a-mesh-drawn-at-its-finest-level)), because its rest pose is
parked flat and a DAG built from it measures nothing in any collapse. So a far body draws every cell
of its grid, up to 65,536 vertices, at any distance, and takes a block of the deformed-vertex pool
for every visible cluster of it, out of a budget shared by everything the frame deforms (8 MiB by
default, [renderer](../subsystems/renderer.md#the-deformed-vertex-pool)); a cluster the budget has
no room for draws its parked rest pose, which on a live body is a hole. The row asks first what the
finest level costs on a 256 × 256 body at the forest's distances, and then for levels whose errors
the state cannot break.

## The measurement

**What it measures**: the body's own share of a frame, as the difference between the same pose
flown with the body and without it. It needs no new counter: every number is a field engine-view
already writes. **The scene** is `content/test-scenes/live-water-far/`: a bowl 4 m deep in a plain,
one live domain of 256 × 256 cells of 0.5 m with its bed from the ground, still water 1 m under the
plain, and a grid body whose grid is the domain's. The state is at rest, so every frame draws the
same surface; the terrain names no material, so the scene loads on a clean checkout. **The sides**:
A is the scene as committed; B is the scene with its `water` block taken out, so the domain still
steps on both sides and the step's cost cancels. **The poses**: the lake's centre from 30, 120, 480
and 1,920 m, 15° over its level — a walker on a shore, across a lake, from a ridge, and where the
forest's far field begins. **The settings** are the owner's: 3840 × 2160, `--raster rt --shadows
rt`, offscreen, no upscaler, `--wait-quiet 20` and the machine's state quoted, the board's power
sampled beside each flight. **The fields**, per flight: from the record's summary the medians of
`gpu_ms` for the cull, the rasterizers, the pool pass and its allocation, the cluster structures,
the resolve and the total; from engine-view's summary line `visible_pairs_last`,
`triangles_hw_last`, `deform_entries`, `deform_pool_used_bytes` and the overflow counts. **The
table** is one row a distance: A, B and A less B for each field, from two pairs flown A B, A B,
each flight three repeats, with one unmeasured warm flight before them.

**The rule that reads it** reads what the pass would save, not what the finest level costs: the
body's A less B at 480 m times **the share of its finest clusters the fitted levels drop there**,
0.52 on this scene (the estimate under "The fitted form": 48 % stay fine, the annulus round the
shore). The fitted levels are built (the pass and its switch, below) when that saving is more than
a twentieth of the pool's default budget (0.52 × A less B of `deform_pool_used_bytes` over 0.4 MiB,
so A less B over 0.77 MiB) or more than 0.05 ms of the frame's GPU total (A less B over 0.096 ms),
both on the mean of the two pairs; otherwise the row is closed with the table, the CPU rule kept
for when a world asks for more bodies. The share is an estimate until the pass's own case counts
the cut on this scene's state. The finest clusters hold about the same vertices each and the pool
holds a block a cluster, so the share of clusters is the share of the pool's bytes and, near
enough, of the body's milliseconds; the coarse clusters that replace them are few. A twentieth, because the pool is the constraint the row was opened for:
a world with twenty such bodies in view would fill it with nothing else deforming. 0.05 ms, because
under that a pass of its own is not worth a frame's attention; the row's point is the pool, and the
milliseconds are recorded for the page.

**What is already known** ([water_live](../subsystems/water_live.md), W212, 2026-11-29, at 4K on a
256² body seen near, `msvc-debug`, not quiet): the pool's live stage 0.0054 ms, the rasterizer
0.086 against 0.055 ms, and the resolve's water branch over the pixels it covers 0.35 ms. So near,
the levels are not where the time goes; the measurement asks what a body costs where it covers few
pixels and every one of its 65,536 vertices is still lifted, placed in the pool and rasterized.

## The two forms, and the one chosen

The row names two: **a fixed set of levels whose errors are bounds the state cannot exceed**, or **a
cut chosen each frame from the state's own relief**. The brief prefers the first unless the other is
cheaper. Reading the cut's test says the other is cheaper, by this arithmetic.

A transition draws its coarser side where its error projects to the threshold or under
(`projected_error` in `cluster_cull.slang`): error / distance × `proj_scale` ≤ `lod_px`. At 3840 ×
2160 with the camera's default 0.96 rad vertical field (`camera_path.h`), `proj_scale` = 2160 / (2
tan 0.48) = 2,074 pixels a radian, and `lod_px` is 1 by default, so **an error of e metres draws its
coarser side only beyond 2,074 e metres**.

**The fixed form.** A bound the state cannot exceed has to hold for any state: a cell beside a dry
one, the water at any height the culling allows. The culling already states that height, since
the state is not read at load: the body's spheres are padded from the parked rest pose to two metres
over the highest bank (`GpuScene::make_water_live`), so a vertex may stand anywhere in that reach,
and a coarse surface over a footprint can differ from the finest by all of it. The reach is the
depth range plus the park plus the bank plus 2 m, at least 2.05 m on any body: **the coarse level
draws beyond 4.3 km**. On the measuring scene's lake (3 m deep, a 1 m bank) it is 6.05 m and 12.6
km. Without the 2 m ceiling, the depth alone: 4 m deep, 8.3 km; the dam break's 0.4 m, 830 m. So a
fixed form under the culling's reach draws a body's finest level at every distance a forest is seen
from; one bounded by the depth alone saves only beyond a shallow body's 830 m, and a fitted span is
never over either bound, so the fitted form draws no finer than the fixed one anywhere.

**The fitted form.** Each transition's error is the larger of the builder's and the **span of
heights the pool's water stage can stand a vertex at, over the transition's sphere, this frame**. A
still lake's open water spans its level's rounding, and a flat dry floor parks flat, so each
coarsens to the largest group that stays on its side of the shore. **The bank does not**: a
transition whose cover holds water and the ground above it spans from the water's level less the
park up to the parked ground, and dry relief costs levels too, since a parked vertex nobody sees
still stands on its ground (rightly: a chord over a dry hollow would show above the ground). On
the measuring scene the plain stands 1 m over the water, so the root spans 1.00 m (from the bank's
-1.05 m to the plain's parked -0.05 m) and draws only beyond 2.1 km; at 480 m (a pixel is 0.23 m
there) a transition stays at its finer side wherever its cover reaches the water and more than
1.6 m up the slope that rises 1 m from the shore at 43 m to the rim at 50 m. **So at 480 m about
half the body's finest clusters stay fine** (an estimate the flight settles: the annulus from 33
to 60 m, the slope ring widened by about a group's width of 10 m, is 7,900 of the domain's 16,400
m²), and the lake's middle and the plain coarsen. A front keeps its step the same way, fine near
and coarse as the step shrinks under a pixel: 0.45 m (the dam break's front) at 933 m. **Its cost**, derived: a
min/max pyramid of the cells, 4/3 × 65,536 texels of 8 bytes, 0.70 MB a 256² body; a pass a frame
over the cells (each reads its own and up to six neighbours, as the pool's stage does per vertex)
and a reduction per level (eight at 256²); one thread per cluster of the body, two covers of at most
four texels each. The body's mesh with every level is about twice its one-level size (W226's
figure on the hollow's 144 × 112 cells: 1,775,056 against 876,320 bytes). Against that: on the measuring
scene at 480 m the pool holds about half the blocks it holds today, fewer on a lake with lower banks.

## The rule (written: `systems/water/live_levels.h`)

**A cell's range.** The pool's stage (`live_water_vertex`, `deform.slang`) stands a wet cell's vertex
at `level_offset + bed + h`; a dry one with no wet cell among the six it reads at its ground less
the park; a dry one beside water on its ground or under it, never under the lower of its ground less
the park and a wet neighbour's level less the park (a carried level is held to the neighbour's level
less the park by the stage's own `max`). `live_vertex_range` gives that range, the stage's own
floats where it is one point. **The pyramid** holds each cell's range at level 0 and the extremes of
four below at each level above. **A transition's cover**: the square round its sphere in (x, z),
grown by a cell on every side (a point at its edge lies in a finest triangle whose corners may be
the next cell out), clamped to the grid, read at the least level whose texel is as wide as the
square's longer side, so at most two texels a side. **The error**: terminal stays terminal; else the
larger of the builder's and the highest hi less the lowest lo over the cover.

**Why the cut stays a DAG.** A transition's two readers, the finer side's parent and the coarser
side's own, carry the same sphere and builder error (`cluster_lod.cpp` copies both from one bound),
so they compute the same float, and a cut is crack-free as before. A transition's sphere encloses
the spheres below it (the builder merges them), floor and division are monotone, a longer square
never reads a lower level, and a texel holds every texel below it, so a transition's cover holds the
covers below and its span is at least theirs. But the builder's spheres nest in floats, within its
own 1e-5 slack and not to the bit, so a cover read from a sphere that pokes out of its parent's could
read a cell the parent's does not. **So the fit then takes, children first, the larger of each
transition's span and its children's own errors, on both its sides**: every own error is at most its
parent error by construction, which is the order `validate_cluster_lod` checks and the cut needs
(the spheres are the builder's, untouched, so its own enclosure is what it was), and the cut is one
cluster on every path. **Why it bounds what a coarse cluster loses**: its vertices are original
ones, each standing in its cell's range; the finest surface under it is made of vertices inside the
grown square; both lie between the cover's lowest and highest; so they differ by no more than the
span. A table built at one level comes back the same bytes (every parent terminal, every own 0).

**Held by** `systems/water/tests/live_levels_tests.cpp` (no device): a cell's range against the
stage's rule cell by cell, a bank standing over the water among them, the stage's six neighbours and not the other diagonal; the pyramid against
the cells' extremes texel by texel; a cover holding its sphere's cells and a sphere inside another
reading no more, over 400 drawn pairs; a 64 × 64 grid's DAG fitted under a still lake, a dam's
break and a bowl, held by the geometry's own `validate_cluster_lod` and every transition's two
readers equal; a still lake's table and a one-level table unchanged to the byte; and over a 0.3 m
step every finest vertex under every coarse triangle within that triangle's fitted error, which the
builder's own error does not cover.

## The pass, and its switch (designed, not written)

**Where it runs**: once a frame for each live grid body, after the frame step has named the state
the pool will read (`GpuScene::set_water_live_source`) and before the first cull, as render-graph
passes that read the state and the bed and write the body's slice of the scene's LOD table, so the
graph orders the cull after them by its own barrier; the builder's slice is kept beside it, uploaded
once, as the pass's input. Three dispatches: the cells' ranges, the pyramid's levels (one dispatch
a level, or one with a group a texel of the top levels), and the clusters' errors. The cull, the
LOD's formula, `geometry::lod_selects` and every other reader of the table are untouched: the table
holds other numbers. The LOD spheres already take the instance's padding (`lod_padding` in
`cluster_cull.slang`), which for a live body is the reach above, so an error is projected from a
sphere that holds the surface, under the ceiling the culling already states.

**The switch**: a tunable `renderer.water.live_levels`, **off**. Off, the generator hands a grid
body with `finest_only` as today and the pass is not recorded: the frame's bytes and pipelines are
today's. On, the generator hands it without, the reader builds every level (a cache entry of its
own, by the key's existing rule), and the pass runs. The tunable is read where the scene is read,
since the levels are built there; how a renderer setting reaches the water generator (a field of
the read's options, as `SceneFileOptions::live_water` reaches its water stage) is the pass's part's
first decision. **The case that holds it**: the measuring scene at 480 m, on, draws fewer pool
vertices than off with the same picture within the threshold's own error, and off draws the bytes
it draws today.

**The question for the owner**, once the table is in: whether a live body's levels fitted to its
state should be on by default. On, a far lake's open water and flat dry ground coarsen while its
banks and fronts keep their cells (on the measuring scene about half its clusters at 480 m), so the picture moves only where a coarse cluster's error is under a pixel, and
the pool and the rasterizer spend what the table says the finest level costs less a pass of a few
microseconds; off, every body draws every cell, as today.
