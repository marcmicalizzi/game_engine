# A live grid body's levels fit to its state

Roadmap W241, 2026-12-16. **Status: the measurement designed whole and its scene committed; the two
forms weighed by arithmetic and one chosen; its rule written on the CPU with its cases
(`systems/water/live_levels.h`), compiled and its six cases passing (2026-12-18); the pass that runs
it on the card and its switch, `renderer.water.live_levels`, off. The pass was written 2026-12-22 and
first compiled and run 2026-12-23 ("The first run", below). Nothing on this page has been flown
yet.**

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
`triangles_hw_last`, `deform_entries`, `deform_pool_used_bytes` and the overflow counts. (2026-12-23:
those names are a windowed run's; an offscreen flight says the pool's bytes and its overflow only in
the line it prints with `--shadows csm`, `pool_used_bytes=`, so they come from a run of their own in
that mode.) **The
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

## The pass, and its switch

`systems/renderer/live_fit.h`, `src/live_fit.cpp`, `shaders/live_fit.slang`.

**Where it runs**: once a frame for all the live grid bodies, after the frame step has named the
state the pool will read (`GpuScene::set_water_live_source`) and before the first cull, as
render-graph passes that read the state and the bed and write the bodies' slices of the scene's LOD
table. The cull, the LOD's formula, `geometry::lod_selects` and every other reader of the table are
untouched: the table holds other numbers. The LOD spheres already take the instance's padding
(`lod_padding` in `cluster_cull.slang`), which for a live body is the reach above, so an error is
projected from a sphere that holds the surface, under the ceiling the culling already states.

**What is found at the load, on the CPU** (`build_live_fit_plan`): everything the state does not
change. The transitions, named by their bound's bits as the rule names them; each one's cover, by
`live_level_cover` operation for operation, so the only division stays on the CPU; and, a
transition, the list of **every** transition under it. The last is how the card does without the
rule's order. The rule raises the transitions children first, each to the largest of its own span
and its children's results; unrolled, a transition's result is the largest over itself and
everything under it, the same set of floats, and a largest does not depend on the order it is taken
in. So one thread a transition takes it from spans that are all written, and no thread waits for
another's result.

**The passes** (four a frame on a 256 × 256 body, whatever the number of bodies): *the pyramid*, a
group of 16 × 16 texels that writes the level it stands on and the four above, twice for nine
levels; *the spans*, a thread a transition, the larger of the builder's error and its cover's
highest less lowest; *the write*, a thread a transition, the largest over its list, into every
cluster that reads it.

**One value for a transition's readers.** `live_fit_write_main` computes `value` once and the same
thread stores it in the parent error of the finer side (`children`) and the own error of the coarser
(`made`); the plan names each word in one transition's lists and no other's, which the CPU case
counts. So a cut is crack-free by what is written and by nothing about the floats.

**The floats are the CPU's.** Per cell the shader does `level_offset + bed`, `+ h` and `- park`, and
a transition one subtraction, with no product beside any of them to fuse, and Vulkan requires the
addition and subtraction of 32-bit floats correctly rounded; the rest is the lesser and the greater
of two. The shader writes each as a `precise` value, and that keyword guarantees nothing here: what
holds the agreement is the device case "live fit: the card's table is the rule's, and a rigid mesh's
slice does not move" (`live_fit_tests.cpp`). What is left is the sign of a zero and a denormal span, which a
device may flush: neither moves a cut, since both are under any error the builder gives a coarse
cluster, and the device case compares the errors as numbers. A device that rounded otherwise would
still draw a cut, by the paragraph above and because each list holds the lists under it.

**Who reads the table on the card, and what orders them.** Only `cluster_cull.slang` reads it, in
every run it makes: the two occlusion passes, each view's, the shadow cascades' and the traced
chain's casters. `record_frame` declares the table, where the frame imported or wrote it, in the
list of scene buffers every pass that reads the scene reads, so each cull stands behind the write
by the graph's barrier; the pool's passes, the rasterizers and the ray chain take the cull's visible
list and never the table. The write stands behind the frame before's culls by the table's import,
which names them (`import_lod_table`, `live_fit.h`). The passes' scratch is one for every
frame in flight and stands behind its last use the same way.

**The CPU keeps the builder's table**, which is the host's copy and is not written. One reader of a
live body's errors is left there: the far reflections' own cut, where a live body is its rest pose,
under the ground, with the switch on or off. The flythrough's census of drawn levels is right: it
reads the `level` of the clusters the card drew, and the pass writes errors alone. No page source
chooses by these errors, since a scene with a grid body is not streamed in pages: the body stands on
the deformed-vertex pool, and streaming is switched off beside it with a warning (`settings.cpp`).

**Two bodies on one mesh** have one slice and two states, so that mesh is fitted to neither: its
transitions are written terminal, its bodies draw at their finest level, as with the switch off, and
the renderer warns once at its creation, with how many such meshes there are and the first one's
index and name (`share_live_fit_sources`). The water generator makes a mesh a body, so only a scene
a host puts together can ask for it.

**What it does not do: the shoreline.** What the rule bounds is a height. A coarse surface lies
within a pixel's height of the finest one, but the waterline is where that surface crosses the bank,
and a height wrong by one pixel moves the line by the pixel over the bank's slope: up to nine pixels
seen from the side where the measuring scene's bank crosses the water (1 in 8.8 at the shore), and
more without bound on a gentler beach. **The default cannot go on before the shore has a rule of its
own**, which is roadmap W384. The one proposed: a transition whose cover holds both wet and dry cells
takes the larger of its span and its cover's width, so the shore's clusters stay until their width
is under a pixel; one bit a texel of the pyramid and one `max` a transition, in `live_levels.h` and
the shader together. The cost flight does not hold the shore either: its pictures are still ones, so
its reducer counts how many pixels changed hands and how far the farthest is from the finest
picture's shore, and says nothing of a line that crawls as the eye or the water moves.

**What it does not do: dry ground.** A dry cell's vertex is parked 0.05 m under its ground, and a
cover that is all dry spans its ground's own relief. So where the dry ground is concave, a coarse
triangle is a chord over it and may stand clear of it, by up to the span less the park, and is drawn
as water with no shore near. A dry hollow 40 m wide and 0.3 m deep inside a body's grid spans
0.3 m, so at 4K a coarse triangle may bridge it from 622 m (2,074 pixels a radian × 0.3 m), and
stand up to 0.25 m over its floor: under a pixel high, and 40 m, 133 pixels, wide. The height is
bounded and the patch is not. On the measuring scene the ground is concave along the bank, round the
bowl: a 16 m chord at 37.5 m from its middle stands 0.09 m over the sand, 0.04 m with the park taken
off. At the finest level a triangle spans one cell, whose chord clears the ground only where the
ground bends by more than the park inside a cell, so **what keeps this from a scene today is that
the switch is off**. The shore's rule (W384) does not mend it: dry covers would need one of their
own, and none is written. It is the second thing the pictures are for.

**A correction to the estimate above** (2026-12-22): the scene's bowl is 4 m × (1 − (r / 50)²)²
deep (`terrain_features.cpp`), so its shore stands at 35 m and not 43, and its bank rises the 1 m to
the rim over 15 m and not 7, steepest at the shore (1 in 8.8). By the same reasoning the annulus that stays fine at 480 m is about 25 to 54 m,
7,200 of 16,400 m², 44 % and not 48. The rule that reads the measurement keeps its 0.52.

**The switch**: a tunable `renderer.water.live_levels`, **off**, read once where a scene is read
(`scene_water.cpp`), since the levels are built there. **The setting does not reach the water
generator, and need not.** The generator says what is true of the file it writes, that its rest pose
measures nothing in any collapse, so it hands a grid body `finest_only` either way; the renderer
owns the pass that makes the levels honest, so its reader is where the word is set aside, for a
body whose shape is a grid, and `SceneWater::live_levels` records that it was. Everything after
reads that record and never the tunable, so what was loaded and what is fitted cannot differ. Off,
the word stands, no body is marked, and there is no pipeline, no buffer and no pass; on, the reader
builds every level under a cache key of its own (`cluster_cache_key` folds `finest_only` in where
it is set), so one derived-data root holds both builds.

**Held by**, all in both states of the default: `systems/water/tests/live_fit_tests.cpp`, the plan
run on the CPU against the rule's table bit for bit and each word written once; two bodies on one
mesh at their finest level; the reader's word and the two builds from one root; on a device, the
pass alone over two bodies between a rigid mesh's rows, three recordings, the errors the rule's,
every other row to the byte, a third recording that allocates nothing, and no coarse cluster over a
dam break's front wherever it stands; two bodies in one scene, far (fewer pool vertices, the still
body's surface within the threshold) and near (a front keeps its cells and keeps them where it goes
next). `live_water_lod_tests.cpp`: the measuring scene from 480 m, on against off, fewer pool bytes
and the lake's middle the lake's, and the body at its finest level with the switch off. How many
fewer, and what the shore did, those cases print and do not hold. `scene_pipeline_list_tests.cpp`: the three pipelines only for a scene with a fitted body.
`motion_tests.cpp`: the two barriers.

**The first run** (2026-12-23, an RTX 5090, `msvc-debug`, once as the card is and once with the
TITAN Xp's absences, the same figures on both). *The pass alone*: every error the card wrote equal to
the rule's over three recordings, no other row moved, nothing allocated on the third. Its check that a
dam's cut is coarse somewhere failed, and rightly: on a body of 64 columns a first transition's cover
is the whole body, so a front anywhere keeps every cell. The case now reads a body of 128, and a case
with no device holds the rule's own cut there. *Two bodies of 64 × 64 from 233 m at 200 rows*: 72 pool
vertices for 10,544; the still body's pixels all its own at the same depths, 37 of the other's 160
changed hands. *A front from under 20 m*: the same 5,848 vertices with the switch on and off, no pixel
moved, where it stood and twenty columns on; the still body beside it saved nothing in that view.
**A still body keeps the builder's errors, and they are not small**: on those flat bodies they run
from 0.04 m on the finest coarse clusters to 1.07 m on the coarsest, so at 4K the last collapses wait
for 2.2 km however still the water is, which the estimates above do not count. *The measuring scene from 480 m at 640 × 360*: 1,034,364
bytes of the pool with the switch off; how many with it on is owed, since the case looked for the
figure in a line an offscreen flight does not print. Its pictures: 1,225 lake pixels off, 1,222 on, 119
changed hands, none further than 2 pixels from the off picture's shore, and the middle's 50 the
lake's in both. The two mended cases have not been on a card since.

**What it costs and saves** (off and on in turn, three rounds, `msvc-release`, 3840 × 2160,
`--raster rt --shadows rt`, reconstruction off, `--wait-quiet`, the medians; not flown, 2026-12-22):

| Distance | Pool bytes, off | Pool bytes, on | Frame GPU ms, off | Frame GPU ms, on | The pass, ms |
|---|---|---|---|---|---|
| 30 m | | | | | |
| 120 m | | | | | |
| 480 m | | | | | |
| 1,920 m | | | | | |

The pass's own time is in the record's `deform_cache` bucket (zone "live fit"), which nothing else
fills on this scene: a bucket of its own would change the frame record's format for one pass.

**The default**: on once its cost is measured (the owner, 2026-12-19). It merges off; the flip is a
later change that carries its figures: the table filled, the shore's rule (W384) written and the shore
measured under it, dry ground looked at, and a decision on what holds the default command, since
`live_water_lod_tests.cpp`'s finest-level case names the switch off.
