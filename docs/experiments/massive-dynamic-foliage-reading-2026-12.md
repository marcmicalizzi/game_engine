# Path-traced animated forests at scale, against this renderer (a reading, 2026-12-19)

**A reading: nothing here was built or run.** The owner found NVIDIA's forest demo two days after it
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

## What does not carry over

- **Their numbers.** One sample a pixel at 1,440 lines through a learned denoiser is not this
  project's target of 3840×2160 with no temporal filter in any measurement, and their four-pixel
  thresholds are set with the denoiser hiding the change of level. At one pixel and 2,160 lines the
  same forest asks more instances than their 3 million.
- **Their reduced level's flat geometry.** Sharing one cluster set across every animation level is
  what their memory figure rests on; a form per ring with its own cut gives that sharing up for a
  cut that thins with distance. Which is cheaper here is a count, not a principle.
- **Translucent leaves, close range, grass.** The paper names all three as outside it.
