# Path-traced animated forests at scale, against this renderer (a reading, 2026-12-19)

**A reading, and since 2026-12-19 the first measurement it asked for** ([R413's, below](#the-measurement-r413-2026-12-19); nothing else here was built or run). The owner found NVIDIA's forest demo two days after it
was published; this page says what it does, which parts this renderer already has, which it lacks,
and what would have to be measured before any of it is taken. Row ids are in
[the roadmap](../roadmap.md).

## Sources and their licences

| Source | What was read | Licence |
|---|---|---|
| van Antwerpen, Gautron, Biddulph, Kubisch, Schmid, Stich, *Real-time Path Tracing of Massive Dynamic Foliage*, Proc. ACM Comput. Graph. Interact. Tech. 9(4), Article 51, July 2026, doi:10.1145/3820021 | the whole text; no figure was opened | CC BY 4.0 (stated on its first page) |
| *Into the Woods: Bringing Animated Forests to Real-Time Path Tracing*, NVIDIA-RTX/Whitepapers, `blogs_demos/forest_blog`, 2026-12-17 | the whole text | CC BY 4.0 (the folder's licence file) |
| nvpro-samples `vk_forest_ray_tracing`: `IMPLEMENTATION_NOTES.md` and `libs/ommlod/IMPLEMENTATION_NOTES.md` | the forest, terrain and scene parts; the library's skeleton, simplifier and card parts | Apache-2.0 by the blog's statement; **the repository's own licence file is to be read before any code is taken**, and the library's card fitting sits on Eigen (MPL-2.0), which ADR-0014 has to be read against |

Not read: any source file, the DirectX port, the 3 GB asset pack (not downloaded; its licence is not
known here).

## What it does

Sixty million plants over 25 km², every one swaying on its own, path traced at one sample a pixel
with two indirect bounces and a shadow ray a hit, at 2560×1440 and brought to 3840×2160 by a learned
denoiser and upscaler, at 60 frames a second on an RTX 4090. The paper's set is 230 plant models, the
demo's 29. Five parts:

1. **Sway by rigid parts, never by moved vertices.** A plant is rigid meshes on a skeleton; a frame
   moves a part by its instance transform, so no deformed copy of any vertex exists and nothing is
   built for a plant that only sways. The pose is stateless: wind field, time and per-bone
   constants.
2. **Parts merge with distance by a motion bound.** Merging a bone into an ancestor costs, for a
   vertex `v`, the sum over the bones between them of `|v - pivot| × (the bone's largest angle)`
   under a nominal strong wind; the mesh's error is the largest over its vertices. A greedy pass
   gives a schedule: an error for every instance count. The merged skeleton's constants are fitted
   (non-negative least squares) so the mean and variance of the motion match the full skeleton's,
   and **the constants are crossfaded between levels**, so a level change is no jump of pose.
3. **Geometry shared across those levels.** The plant's meshes are flattened into plant space once,
   cut into clusters, and each cluster's structure is built once; a level is only a regrouping of
   the same clusters into fewer bottom-level structures. The paper names the price: past that one
   reduced level the geometry does not get simpler until the last proxy, and noise rises with
   distance.
4. **Leaf detail as opacity micromaps where that is fewer bytes.** After an edge contraction that
   refuses to thin foliage (a vertex is frozen at 95% of the error at which its feature would
   collapse), the mesh is chunked by an oriented-box tree; a chunk becomes three perpendicular
   equilateral proxy triangles with micromaps when `c0·n_i + c1·A·ρ < c2·n_t·n_i` (instances `n_i`,
   triangles `n_t`, proxy area `A`, micro-triangle density `ρ`; the constants fitted to measured
   sizes), else it stays triangles. The micromaps are two-state and dithered, coverage shared out
   between the three planes so the total is the source's area (without it the reduced level covers
   11% more of the screen); shading is a sparse record a micro-triangle (a normal, a UV, a material
   reference, front and back, 128 bits), 16 opacity samples to a shading sample. A shading-time
   correction leans a baked normal toward the view, `n' = (1 - w)n + w·v` with
   `w(μ) = -0.231μ² + 0.293μ + 0.127`, `μ = n·v`, because projection onto a card over-counts
   grazing triangles.
5. **The far field and the top level.** The last level of every plant is three masked triangles on
   its bounding box. Past the distance where a plant's whole motion is inside the error budget,
   the larger plants of a 128 m cell are baked into one structure, and the low ones are stamped into
   the terrain's height and shading (a per-layer delta applied with XOR, so adding and removing are
   the same operation). The top level is partitioned: a quadtree over a grid of instance counts,
   about 1,024 instances a partition, and a frame rebuilds only partitions holding an instance that
   moved or changed level. Last frame's coverage on screen, per plant, relaxes the level and the
   animation of what is occluded or off screen.

Its screen thresholds are 1, 4 and 4 pixels (contraction, micromap proxy, merging) at a height of
1,440 and a 60° field. The paper measures the partitioned top level at **40% off the frame** against
a whole rebuild (the demo's page says 25% on its smaller set), an instance budget of 3 million
against about 4 billion at full detail, and the clusters and micromaps together at 46 times less
memory for the reduced levels' structures; the demo's scene data is 6.0 GB.

## Against this renderer

| Theirs | Here | Where |
|---|---|---|
| cluster structures built once and shared | **have** | the resident cluster structure cache, one structure a mesh for a rigid distance form |
| a form that stops swaying where its motion is not seen | **have**, and stricter: one pixel of reach at 3840×2160 where theirs is four at 1,440 | [a swaying mesh's form by ring](../subsystems/renderer.md#a-swaying-meshs-form-by-ring) |
| the motion bound itself | **have**: the cull's padding and `measure_sway` are the same sum of turn times distance up a part's chain | the same section |
| cards for leaf detail, a whole-plant proxy | **have**, as alpha-tested clusters with baked atlases and conservative four-state micromaps; the shadow rays read them two-state | [impostors are masked clusters](../subsystems/renderer.md#impostors-are-masked-clusters), [opacity micromaps](../subsystems/renderer.md#opacity-micromaps) |
| a far forest merged per cell | **have** | [the far forest](../subsystems/renderer.md#the-far-forest) |
| geometry that gets simpler with distance | **have, and they do not** past their one reduced level: the cluster DAG's cut | [geometry](../subsystems/geometry.md) |
| **sway with nothing built** | **lack**: a swaying tree inside its sway rings is posed vertex by vertex into the pool and its clusters are built from the pool every frame | [the deformed-vertex pool](../subsystems/renderer.md#the-deformed-vertex-pool) |
| **a partitioned top level** | **lack**, read on 2026-11-11 and estimated at about nothing for 250,000 slots, 1 ms near 500,000 to 700,000 | [the DXR reading](dxr-clustered-ptlas-2026-11.md) |
| cards chosen by bytes, and coverage and normals corrected for projection | **not checked**: this chain's cards are chosen by coverage error | [flora](../subsystems/flora.md#the-impostor-chain) |
| low plants stamped into the ground far away | **lack** | |
| last frame's coverage relaxing what is hidden | **lack** for animation; the cull's occlusion test is the picture's only | |

## What would carry over, and what has to be measured first

**Rigid-part forms for the middle rings.** This engine's sway is not rigid: a part *bends*, each
vertex taking its part's turn scaled by a weight that runs 0 to 1 along the part
([flora](../subsystems/flora.md#motion)). A rigid form is therefore an approximation here, with a
bound that is simple arithmetic: a part of length `L` turning `θ` at its tip, the weight linear in
arc length, differs from one rigid piece turned `θ` about the pivot by at most `θL/4`, and from `n`
chained pieces by `θL/(4n²)`. A broadleaf limb of 4 m at twice its mean lean (0.06 rad) is 6 cm as
one piece, a pixel at about 125 m at the owner's projection (0.48 mm a metre of distance), and
1.5 cm as two, a pixel at about 31 m; this is the page's own estimate, with the parents' share left
out, and no measurement. The fit to what exists is close: a form is already chosen per ring, a
form's static structure is already shared by every placement, and the solver already emits every
part with its pivot and parent. The new kind of form is a cut split into motion groups, each a
static structure posed by a transform, drawn by every rasterizer from the same transforms so the
traced cut stays the rasterized one. The pool keeps the nearest ring, which is where the paper says
its own method stops. **Measure first (R413):** how much of a forest frame's cluster build,
bottom-level build and pool pass is swaying trees between the nearest ring and the still ring, and
how many instances the split adds. The forms themselves are R414 and wait on those numbers.

**The partitioned top level, read again with that count (R415).** The November estimate turned on
the slot count and on the eye being the frame's origin; rigid parts multiply the slots, and
partition translation by world cell is the fit it named. The paper's 40% is at 3 million instances.

**Three checks on the card chain that cost a capture each (G309).** Whether a card level covers
more of the screen than the level it replaces (theirs did by 11% before the correction); whether it
is darker with the light behind the eye (the normal bias, and the polynomial above is a candidate
correction, fitted to a random triangle soup); whether a level's cards could be chosen by bytes.

**Low plants as ground far away (G310)**, for the sward's far field, and **a per-cell wind peak
(R416)** deciding where sway is skipped (theirs scales a plant's distances by how far its bones
exceed the nominal angle; here the still rule reads one session-wide wind).

**Last frame's coverage, for pose and level only (R417).** A plant hidden or off screen the frame
before could take a coarser form and no pose; its presence stays, since shadows and the bounce
still need what the eye does not see.
[R413's measurement](#the-measurement-r413-2026-12-19) put the sway of both rings at about 0.3 ms
of a 15.9 ms frame on the card and 1.2 ms of the CPU's pose. What is counted
[below](#what-owns-no-pixel-r417) is the form's half; the CPU's pose is not in that count and stays
with the row.

## What owns no pixel (R417)

**Written 2026-12-20; its device cases are owed, and the table below is empty until its flight.**

**The census.** With `--census` and `renderer.rt.census_coverage` (false), the census's second
pass reads each frame's ids once — the capture's under `--census-pixels`, otherwise
`SceneRenderer::read_last_frame`, which draws nothing, so the history the census flies is the timed
pass's — and marks the (instance, cluster) pairs and the instances that own at least one pixel.
Every entry of the frame's visible list is then counted with its cluster's triangles
(`renderer::CoverageCounter`, `coverage_census.h`):

- **drawn or caster**: each view's drawn runs, then its casters' run. The casters' run holds the
  clusters the cone test kept out of the picture *and* the volumes round the eye, the water's mirror
  and its floor; neither the list nor the cull's counters tell those apart (`Stats::shadow_casters`
  counts them together), so the split is a difference with the volumes switched off, as those
  pages already say;
- **pair seen, pair unseen in a seen instance, instance unseen**: a pair some pixel names; a pair
  no pixel names of an instance that owns some pixel; an instance that owns none. A caster is never
  "pair seen" (nothing draws it): one whose pair a pixel names is counted in its class and again as
  `casters_named`, which a correct frame leaves at 0;
- **what the chain does with the instance** (`GpuScene::rt_instance_kind`, the chain census's eight
  kinds: built by the frame and deforming 0, built by the frame and rigid 1, the cache's 2, a static
  form 3, and each again plus 4 where the caster policy leaves the instance untraced), at its rank
  in the drop order (0 the load's, a tail's ring + 1), and a ninth kind for an instance the scene's
  table does not hold, so the classes partition the list and their sums are its entries and its
  triangles.

Beside them: an id naming a pair no drawn entry holds is counted apart (`unlisted`, the first four
named), and the **instances seen at a counted frame and owning no pixel of the one before**, with
their entries and triangles: what a lever reading last frame's coverage would have drawn coarse.
The census counts the path's frames one after another, so two counted frames are one path frame
apart (a sixtieth of a second at a flight's clock, or the path's own rate when it is resampled),
and the number is per path frame at that rate. The run's sums are the summary's `coverage` block,
and each frame is a `coverage census` log line beside R152's `chain census`. Off, nothing is read
back, nothing allocated and the block is null (the summary's writer writes every field of its type,
so every summary carries the key); nothing of it is in the timed pass.

**What the counts do not see.** "Pair seen" is over the whole frame: the id image is every view's
rectangle together, so with several views an entry of one view counts as seen when another view's
pixels name its pair (the flight has one view, and the block says how many). A pixel whose pair
the id read cannot turn into an instance and a cluster is written as no id and counted here as
uncovered, not as unlisted; the capture's own covered count (`CapturedFrame::covered`) would differ
from `pixels_covered` by exactly those pixels, so a difference between the two, if a later hunk
prints them side by side, names pairs the scene's table lost, and none should exist. Under `rt`
the cache's and the static forms' instances (kinds 2, 3, 6, 7) are traced from structures not
built from this frame's cut; a hit on one of them that names a pair outside the drawn run is
`unlisted`, and the entries of those kinds then read "pair unseen" for pairs the picture does show
at another level. Their instance column is untouched, which is the column the lever reads; a
non-zero `unlisted` count is that, and says how far those kinds' pair columns are to be trusted.

**How each column is read, by raster.** Under `--raster rt` the ids are the ray path's and the
drawn run is the frustum's cut with nothing occluded dropped, so "drawn, instance unseen" is
exactly what the frame builds into its structures for instances hidden behind others or too small
to own a pixel. Under `hw` **without traced shadows** (with them the settings resolve occlusion off
under `hw` as well, and the `hw` column reads as the `rt` one) the two-pass occlusion has already
dropped what the Hi-Z hid, so the
same column is what survived a conservative Hi-Z and lost the depth test, or is smaller than a
pixel: a measure of the Hi-Z's slack, not of the occlusion, and a frame's structures there are built
from that same drawn run. The row's interest is the traced frame; the `hw` column is for comparing
the two culls, never for the lever.

**The table** (the acceptance flight: the forest's staging at its standing view and the two
hillside marks R397 names, 3840 × 2160, `--raster rt --shadows rt`, the bounce on, reconstruction
off; mean per counted frame; the timed pass's milliseconds and the recorded `machine_state` beside
them):

| pose | drawn: seen / pair unseen / instance unseen (entries) | the same, triangles | of instance unseen, kinds 0, 1, 4, 5 | casters: pair unseen / instance unseen | newly seen a frame (instances, entries) | `clas` ms | `rt` ms | `trace` ms | machine state |
|---|---|---|---|---|---|---|---|---|---|
| standing view | | | | | | | | | |
| hillside mark 1 | | | | | | | | | |
| hillside mark 2 | | | | | | | | | |

**The lever, weighed and not built.**

- **Only an instance wholly unseen can take a coarser cut.** A cut is one threshold an instance
  (`gfx::CullParams`' LOD test, run in the instance's frame), and the DAG's cut is crack-free only
  where one threshold holds across the instance: a coarser threshold over part of it would open
  seams at the boundary. So the census's "instance unseen" column is the lever's whole reach; "pair
  unseen in a seen instance" is out of it however large it is.
- **What a newly seen instance costs the picture.** For the one frame after it comes into view it
  is drawn at the relaxed threshold: its projected error is at most that threshold, in pixels,
  instead of the picture's one. The census's newly seen count says how many instances a frame that
  happens to, and their entries how much of the picture. What would bound it: relax only instances
  unseen for more than one frame (a newly seen one was then seen within a frame of its own coarse
  form), keep instances within a screen margin of the frustum's edge or of an occluder's silhouette
  at full threshold, or cap the relaxed threshold so its error stays inside the still rule's one
  pixel at 3840 × 2160 (renderer.md, "A swaying mesh's form by ring"). Which is enough is the
  table's newly seen column read against the frame's pixels, not a choice made here.
- **A seen instance's own shadows are untouched**, because the lever changes no seen instance's
  cut: the triangles a seen surface shades from, and the structure its own rays meet, are what they
  were. What changes is the shadow and the bounce an unseen instance throws onto what is seen; its
  coarser cut still casts (its presence is kept), at a geometric error of at most the relaxed
  threshold projected at its own distance, which is the bound a shadow's edge on a seen receiver
  moves by.
- **What it would have to show to pay.** The structures a coarser cut saves are the ones the frame
  builds itself: kinds 0, 1, 4 and 5. The cache's and the static forms' (2, 3, 6, 7) are built once,
  and a coarser cut of theirs changes only references. If `s` is the share of a frame's built
  entries that are "instance unseen" and a cut one DAG level coarser keeps about half the clusters
  (`c` ≈ 0.5, the DAG's own halving; to be read off the census, not assumed), the chain saves about
  `s · c · rt` of its milliseconds, `rt` including `clas`. At R397's hillside marks `rt` read 10 ms,
  so a saving of 1 ms (a size chosen here as worth a lever, not a measured spread) needs
  `s ≥ 1 / (0.5 · 10)` = 20 %; at R413's standing view, where the whole frame was 15.9 ms, the
  table's own `rt` replaces the 10. Against it stands the cost of the coverage itself in the frame:
  a pass that marks the instances the visibility buffer names (one read of 8.3 million ids at
  3840 × 2160, a few tenths of a millisecond by the resolve's own reads; measured with the lever,
  not here), so the lever breaks even near `s · c · rt` = that pass. `trace` gains too, since an
  unseen instance's coarser structure is cheaper to traverse for shadow and bounce rays, and the
  census does not count it.
- **What it would need dealt.** A field of `gfx::CullParams` (the address of a per-instance
  coverage bit array and the relaxed threshold), which is nobody's today; a buffer of a bit an
  instance written each frame from the visibility buffer and read by the next frame's cull; and,
  under `hw`, a rule for how it meets the two-pass occlusion, which already reads last frame's
  depth for the same instances. None of it is written.

## The measurement (R413, 2026-12-19)

**How it was flown.** The forest's staging (v41: its scene, derived data and materials, read and
not written but for the engine's own stamp on the micromap generation it read, the `used` file
every load writes), its standing view along the after-merge loads' `standing-path.json`, 300 frames three times
(901 records), at the forest's setting: 3840×2160, `--raster rt --shadows rt`, the bounce with its
guide and memory, the opacity micromaps, the accumulation on, wind 0.7, the world's tiles with the
far terrain at 6; `--offscreen`, `--wait-quiet 20`, a pipeline cache of the run's own. The probe's
`msvc-release` engine-view, its first load cold and thrown away. The levers are
[the renderer's two](../subsystems/renderer.md#what-a-rings-sway-costs): the census counts the
trees the poser holds by ring, and the still mask places a named ring's trees rigid at their sway's
padding, so a load with a ring still against one with none is that ring's sway, pass by pass, by
the passes' own timers. An RTX 5090; the loads before 22:30 ran with others' CPU 4 to 15 % and the
card idle at their ends (L3 to L6 quiet by the harness, L1 and L2 not), M1 beside the night's builds
(others' CPU 47 to 55 %, not quiet: its card times are the card's, its CPU pose an upper bound).
Board watts 418 to 427 in every load.

**What sways.** 590 trees: the load's one (850 parts) and the tail's 589, **293 in ring 0 with
16,298 parts and 296 in ring 1 with 54,789**; nothing past ring 1, which the still rule already
holds rigid. The pose tables hold 38.4 MB for them.

| load | rings still | cluster build | bottom-level build | top level | pool pass | motion | ray pass | GPU total | span | CPU pose, mean | tail room |
|---|---|---|---|---|---|---|---|---|---|---|---|
| L1, L4 to L6, M2 (none, and rings 2, 3) | — | 0.20 | 0.20 | 0.58 | 0.01 | 0.24 | 1.44 | 15.71 to 15.78 | 15.92 to 16.04 | 1.21 to 1.37 ms (M2 0.74) | 40.9 MB |
| L2 | 0 | 0.16 | 0.21 | 0.59 | 0.01 | 0.18 | 1.41 | 15.57 | 15.80 | 1.05 | 31.6 MB |
| L3 | 1 | 0.18 | 0.20 | 0.59 | 0.01 | 0.14 | 1.45 | 15.63 | 15.82 | 0.73 | 9.6 MB |
| M1 | 0 and 1 | 0.13 | 0.20 | 0.59 | 0.01 | 0.14 | 1.36 | 15.44 | 15.63 | 0.12 | 2.3 MB |

(GPU milliseconds, medians of each load's 901 records; the five loads with every tree swaying
agree within 0.01 ms in every pass but the total and span, which they hold within 0.07 and 0.12.
The CPU's pose is the summary's mean over the posed frames, the cold load's included, and it is the
noisy column: M2, beside the night's builds at 22:55, read 0.74 ms with every tree swaying, so a
ring's share of it is good to a few tenths.)

- **The swaying trees cost this frame about 0.3 ms of 15.9 on the card and 1.2 ms of the
  poser's CPU.** Ring 0's 293 trees: 0.04 ms of cluster build (1,482 of 6,189 clusters built a
  frame), 0.06 of the motion pass, 0.15 to 0.2 of the total. Ring 1's 296: 0.02 of cluster build,
  0.10 of the motion pass, 0.1 of the total, and 0.6 ms of the pose and 31 MB of the tail's room,
  since its trees carry three times the parts of ring 0's.
- **The pool pass and the bottom-level build are not where it goes**: the pool pass is 0.01 ms with
  every ring swaying and with none, and the bottom-level build 0.20 in every load. A swaying tree's
  per-frame cost here is its cluster build and its motion vectors on the card, and its pose on the
  CPU.
- **What a split into rigid pieces would add** (R414's count): one piece a part adds 16,005
  instances in ring 0 and 54,493 in ring 1; two pieces a part 32,303 and 109,282. The scene's
  instance table holds 1.6 million slots at this view, so two pieces a part over both rings is 9 %
  more slots, and every one a top-level instance the frame writes.

So at this view a rigid-part form would buy back at most the 0.3 ms and the 1.2 ms of pose the two
rings cost, and add up to 141,585 instances; the pose, not the card, is the larger share, and ring
1's is the larger. A view nearer the trees or under a gale was not flown, and the census reads the
trees the poser holds, not the ones drawn, so the row stays open for a walk of the forest's path.
A tree placed still is padded once, at the rung of its write: the padding ladder walks only the
swaying trees, so the cull keeps its choice over it while the ladder holds that rung, which holds
for a measurement from a load. Since 2026-12-20 the mask is read once a tile commit, so the
admission's budget and the slots' writes agree when another thread sets it.

### The walk, still to be flown (2026-12-21)

A standing view cannot size the walk. With every plant held rigid the forest's walk was 2.9 to
3.0 ms a frame shorter, the cluster structures 1.81 of it, at 92,064 structures a frame against
4,701 ([the frame's waits](frame-waits-on-the-card.md), 2026-12-05, upper bounds), and an older
census put nine tenths of what the worst place builds on the sward (roadmap R152, 2026-11-12, before
the far field stood at rest). Three rows want those milliseconds and each removes another part: rigid
pieces for the trees (R414), the sward drawn without structures (R226), and a cheaper build for
whatever is left. So the walk is counted before any of them is judged:

- **The table**: `--census` with `renderer.flora.ring_census` over the walk, native 3840×2160,
  `--raster rt --shadows rt`, the bounce on, no accumulation. The summary's `flora.built` has the
  structures built and the pool blocks by mover and ring, and `drawn_only`, R226's whole return from
  the chain ([how it is counted](../subsystems/renderer.md#what-a-rings-sway-costs)).
- **The price**: the same walk with the still mask naming no ring, ring 0, ring 1 and both, the
  census off, the passes' own timers giving each ring's share in milliseconds. A ring's share of the
  cluster build's saving should be its share of the structures. If the two differ by more than the
  flights' own spread, the census is not reading what is built and nothing is concluded.
- **One flight in a strong wind**, since the standing view had 0.7 and no gale.
- **The replayed session** has the trees' census and the still mask only: the read-back pass flies a
  camera path, and a replay has none.

It scales down by memory first: a structure and a pool vertex cost their bytes on any card, so the
counts carry to a smaller one where the milliseconds do not.

## What does not carry over

- **Their numbers.** One sample a pixel at 1,440 lines through a learned denoiser is not this
  project's target of 3840×2160 with no temporal filter in any measurement, and their four-pixel
  thresholds are set with the denoiser hiding the change of level. At one pixel and 2,160 lines the
  same forest asks more instances than their 3 million.
- **Their reduced level's flat geometry.** Sharing one cluster set across every animation level is
  what their memory figure rests on; a form per ring with its own cut gives that sharing up for a
  cut that thins with distance. Which is cheaper here is a count, not a principle.
- **Translucent leaves, close range, grass.** The paper names all three as outside it.
