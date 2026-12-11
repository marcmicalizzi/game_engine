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

## The cut the count releases (designed, nothing built)

In `cluster_cull.slang`, after `handoff_outside`, a pair of a deformed instance with a hand-off role or
a thinned band whose deform record poses it as a field leaves the cut when the keep drops every part
its cluster holds. To be exact the test must be `deform.slang`'s keep and nothing near it: the same
blade hash and order stream, `handoff_keep` at the same root distance, computed from the **frame's**
eye as the pool pass computes it (`FloraFieldFrame::eye`, not a view's camera, so a second view or a
shadow cascade's run drops what the pool would collapse and nothing else) and at the pool's clock for
the age. Then the pool, the rasterizers, the ray path and the shadow casters all lose a pair that
each of them met only as triangles of no area, and the traced picture still matches the rasterized
cut word for word. A geometric test on the cluster's rest sphere is not exact: a cluster can hold a
blade's upper vertices without its root, so the sphere does not bound the roots, and a sphere test
needs a margin of the mesh's longest part, which the cull pass does not have. The exact test costs a
loop over the cluster's vertices (up to 64 motion records and joint loads) on every thinned pair; that
is why the count, which is the same loop, also says what the test costs in the `cull` zone. A case
in a test file of its own would hold identical visibility buffers with and without the cut on both
tiers. The cull pass reads two addresses it does not have today, the frame's deform records and the
meshes' motion records: `gfx::CullParams` grows by them (the scratch build took 32 bytes, 1,856 to
1,888), so its size-table pin moves and the cases that pin the block run.

The cut is G285's next step: the test above in the cull pass behind nothing (it changes no picture,
and a scene with no thinned sward pays one test of an instance's role and band a pair), the
case, the cull module's compile and the pipeline's registers before and after, the renderer's cull
and sward cases on both tiers, and the meadow before and after in three interleaved pairs.
