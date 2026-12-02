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
