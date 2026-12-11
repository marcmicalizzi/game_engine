# The sward's pairs dropped whole (G285)

The count of the pairs whose every part the keep drops, on the walked meadow, and the cut it
releases. The reading from the cooked data, the line said before the count (3 % of the cut) and
the first attempt (2026-12-08) are on [grass sward](grass-sward.md#the-pairs-the-keep-drops-whole).

## The count, 2026-12-11

**The line, held before the first flight**: 3 % of the cut (drawn pairs and shadow casters, the
clusters `clas` builds), which at a cost in proportion to the clusters built is 3 % of `clas`,
0.15 ms of the 4.89 the walked meadow read on 2026-12-08, under the span's spread between flights of
one side. The proportion is itself an assumption (a dropped pair's parts are triangles of no area,
and a build may cost by triangle or by cluster), so the count is read first and the `clas` figure
second: a count past the line whose `clas` shows no saving would not release the cut.

**How it was taken.** A scratch build of main of 2026-12-10 (`c97b90c5c`), never committed: the
cull pass runs `deform.slang`'s keep over every vertex of a thinned pair's cluster (its motion
record, its part, the blade's root and hash, the instance's seed, the order against `handoff_keep`
at the root's distance from the frame's eye) right after `handoff_outside`, and drops the pair when
no part is kept; a mode read once from the environment switches it on, so one binary flies both
sides. The walked meadow (`g257-habit`, `--terrain-far 0`) from the walker's stand (6, 1.7, 8)
facing (0, 0.3, -12), the owner's settings at 3840 x 2160, 15 h, `--time-rate 0`, zones in the
record, 300 frames three times after 60 of warm-up, `--wait-quiet 20`, each flight under the
machine's GPU lock; the exact keep's flight first (02:53, its own cold load and the sward's cook into
a scratch derived-data root), the base's second (03:05). Not quiet: other rows' builds and device
tests queued beside both (the CPU 29 and 32 % busy at the starts, 36.7 and 27.4 GB free physical).

| median of 900 frames | base (mode 0) | the exact keep (mode 1) | difference |
|---|---|---|---|
| visible pairs | 236,089 | 223,050 | -13,039 (-5.52 %) |
| shadow casters | 158 | 158 | 0 |
| clusters built (`rt_built`) | 236,247 | 223,208 | -13,039 (-5.52 %) |
| `clas` ms | 4.846 | 4.596 | -0.250 (-5.2 %) |
| `deform`, `blas` ms | 0.269, 0.580 | 0.246, 0.570 | -0.023, -0.010 |
| `cull` ms | 0.066 | 0.117 | +0.051 (the loop) |
| GPU span ms | 16.39 | 16.29 | -0.10 |
| `gi sample` ms | 0.701 | 0.956 | the bounce at another level |
| board W (busy median) | 415 | not recorded | |

**The count says yes**: 5.5 % of the cut is dropped whole by the keep, past the line of 3 %, every
one a drawn pair (the casters do not move). Each count moved by at most 13 pairs within its flight
(236,085 to 236,098; 223,046 to 223,059), so the difference is the cut's and not the walk's; the base's 236,089 is
the figure G282's binary named at this stand on 2026-12-07. `clas` falls by 5.2 %, as the proportion
said it would (5.5 % of 4.846 is 0.267): a build that costs by the clusters it is given, and a saving
the frame keeps. It is one flight a side and an upper bound beside others' work: the three interleaved pairs are owed. The
span is not a figure here, because the bounce ran at two levels in the two processes (R323's: 0.70
and 0.96 ms of `gi sample`); with that taken out the exact keep's flight is about 0.36 ms the
cheaper. The loop costs the cull pass 0.05 ms on this view, a fifth of what it saves; the board's
power was not recorded over the exact keep's measured frames (its sampler's window ended during the
cook). The scratch build's third mode, an edge's pairs
dropped by their rest sphere alone, was not flown: whether such a test reaches the same pairs is not
known.

## The cut (written 2026-12-11, not yet compiled or run)

**What it is.** In `cluster_cull.slang`, behind the LOD selection and before the Hi-Z test,
`field_pair_dropped` leaves out a pair of a field instance the keep thins (a hand-off role, or a band the density share or an
edge thins) when the keep drops every part its cluster holds. A geometric test on the cluster's rest
sphere was not taken: a cluster can hold a blade's upper vertices without its root, so the sphere
does not bound the roots, and a sphere test needs a margin of the mesh's longest part, which the cull
pass does not have. The test is the keep itself, a loop over the cluster's vertices.

**It is the pool pass's keep, not a copy of it.** The blade hash, the instance's seed, the order
stream and the comparison with `handoff_keep` moved out of `deform.slang` into `field_rest.slang`
(`field_hash`, `field_seed`, `field_blade_hash`, `field_part_kept`, with `field_keep_applies` for
the role-or-band test and `field_posed` for the record), which the pool pass already included and
the cull pass now includes, and both passes call them. The pool pass computes the same operations
in the same order as before, so its pictures move by nothing. What the cull pass hands the keep is
what the pool pass hands it (the list below); what it does with the answer has a slack towards
keeping, because the one source is two compiles.

**The slack.** The keep's arithmetic is not `precise` (only `instance_from_eye` is), so the cull's
pipeline and the pool's may contract or order it differently and round a part's keep a few ulps
apart; a part whose order lay between the two would then be cut with its pair while the pool kept
it, a blade gone for a frame. The cull therefore asks `field_part_kept_within`, a second entry
beside `field_part_kept` (the pool's, unchanged, so no operation is added to its path), and keeps a
part when it is kept within the slack. The bound, with e = 2^-24 and only the assumption that each
operation is correctly rounded or fused: the root's position is three dots of three products plus
`from_eye`, four operations a component, so two evaluations differ by at most 8e·S, S the sum of
the terms' sizes (|rows|·|root| + |from_eye|, summed over the components); `length` adds at most
10e·d, and S ≥ d, so the two distances lie within 18e·S. The rest of `handoff_keep` at a given
distance (two divisions, the edge's `0.5 + (along - line)·2`, two products, each of a value at most
1) lies within 32e between two evaluations. `handoff_keep` is monotone in the distance for every
role, so the cull takes the larger of its keeps at d ∓ 16·18e·S and adds 16·32e: a sixteenfold
margin on both, the distance's scaled as its error is (about 1 mm at 50 m of S), so it holds at any
distance and for any band, a zero-width band's step included, which a slack on the keep alone would
not cover. A pair dropped is then one whose every part is clearly collapsed; a pair kept is posed
part by part by the pool, so the picture is the pool's either way.

- **The eye.** The pool pass measures a root from `FloraFieldFrame::eye`; the cull pass from
  `CullParams::eye`. Both are the frame's origin, `gfx::frame_eye(frame_eye(frame.camera))`, written
  in `SceneRenderer::record_frame` (the field block through `GpuScene::flora_frame`), and
  `instance_from_eye` reads only the cell, the local and the residual, not the `masks` word the
  cull's copy also carries. A view's camera (`CullParams::camera`) is not read, so a second view
  drops what the pool would collapse for every view and nothing else.
- **The clock.** The pool pass reads the field block's `push.w`, the cull pass `handoff_tick`; both
  are `GpuScene::handoff_tick()`, read after `flora_frame` has advanced the frame count, in the same
  frame.
- **The record and the parts.** The cull pass reads the same deform table the pool pass is handed
  (`deform_table_address`, final before the views' blocks are filled) and the same motion records
  (`GpuScene::flora_motion_address`), at the same vertex (`cluster.vertex_offset + i`). A vertex
  whose record names no part of the table stays at rest in the pool pass, so it keeps the pair; a
  record the pool pass does not pose as a field (`field_posed`: the terrain and water stages come
  first, the field bit, a part table) keeps every pair.
- **When the pool pass poses at all.** The renderer sets the cut (`set_field_cut`) only in a frame
  whose pool pass runs (`ResolvedSettings::deform_pass`) with a field block (`flora_table`): without
  one, `field_vertex` returns every vertex at rest.

The loop asks a part once per run of its vertices in the cluster (a part's vertices are adjacent and
all read its root), so a finest cluster of about 19 blades is about 19 evaluations, not 64.

**Why nothing drawn changes**, from the code:

- **The visible list's runs.** A dropped pair takes no entry in the hardware or the software run,
  so no pool block; with the cut off, its entry's block held every vertex at its part's root
  (`field_vertex`), so its triangles had no area and no rasterizer covered a pixel with them. The
  occlusion pass's flags do not mark it, which moves it between the two passes and nothing else: a
  pair of no area wrote no depth to the Hi-Z either way.
- **The ray path.** The records the chain builds come from the same runs; a dropped pair's cluster
  structure was triangles of no area that no ray meets, so the traced picture keeps its relation to
  the rasterized cut.
- **The casters.** The cut runs after the frustum, cone and caster-volume tests and drops a pair
  whether they made it a drawn pair or a caster. A camera block's caster run is given pool blocks
  and deformed like a drawn run (renderer.md, "Shadows"), so the caster such a pair would have been
  was triangles of no area too; G269's near-field casters are entries of the same kind.
- **A second view.** The test reads the frame's eye, never the view's, and the pool pass poses an
  entry once whatever view appended it.
- **A shadow cascade's run.** Left whole: the renderer sets `field_cut` on camera blocks only and
  the shader refuses it on a cascade's block, because a cascade may draw an entry at its rest pose
  (`deform_alloc.slang`, `entry_need`: the caster policy's `k_instance_shadow_rest`, the rest
  distance, the cascade's texel), every part shown.
- **A field at rest** (R152) is never cut: `field_rests` is false for a thinned instance and a near
  form, and a far form at rest stands past its band's end, where its keep is one.

**Where the picture can still differ: the pool's budget.** An entry the pool had no room for draws
its rest pose, every part. Without the cut such a pair's parts showed whole when the budget ran out;
with it the pair is gone, and the entries it no longer takes leave room for others. Both are
overflow, which the frame counts (`DeformAlloc`'s overflow words), and the cut moves it towards what
the frame means. A streamed scene's pages are not moved: the requests are made in the LOD
selection, before the test, as without the cut (a request decides what the cut can select, so a
test before them would move the selection), and a dropped pair marks its page read as a drawn one
does, since the cut still selects it and a page nothing marked would be the first to go and turn
the selection back to its parent.

**What it costs when it does nothing.** The test sits behind the LOD selection and before the Hi-Z
test, so only a pair the cut selected reaches it: every level of a thinned instance's DAG but its
cut's is gone before the loop, and the count's scratch build, which tested before the selection and
paid +0.05 ms of `cull`, is an upper bound the cut's own flight replaces. A selected pair of an
instance with no role and no thinned band pays the block's `field_cut` and `cascade` words, which
every thread of the dispatch reads alike, and one test of the instance's flags and band, which the
pass has loaded already; nothing else is read. With no field in the frame (no flora stage, or the
pass off) the block's word is 0 and the test ends at it. A part the loop asks costs two keeps where
the pool's costs one (the slack's two distances) and three dots for its size. The block grows 32
bytes (1,856 to 1,888: the two addresses, the word, three pad words). The compile seconds and the
pipeline's registers before and after, and the walked meadow before and after, are owed to the
first build; the flight decides the figure.

**What holds it.** `systems/renderer/tests/sward_cut_tests.cpp`: two thinned patches — an edge whose
line leaves about 69 % of the square on its zero side, and a near form whose band lies across the
patch — drawn on the hardware, vertex and software rasterizers and the ray path with the cut and
without it (`SceneRenderer::field_cut`, the switch a test clears), the ids and the depth the same
bytes, and the ray path's difference from the hardware rasterizer the same count either way; and a
count, the edge's visible pairs fewer with the cut, so the first case cannot pass by the cut doing
nothing.
