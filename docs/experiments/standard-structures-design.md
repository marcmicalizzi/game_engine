# Tracing with the standard acceleration structures: a design (R498, 2026-12-25)

**A design. Nothing is built, run or measured.** It says what a card with ray queries and no cluster structures would trace, for the roadmap rows R498 and R446. Every figure is an earlier page's, named where it stands, or arithmetic on one, said as such. What the Vulkan specification requires was read in the machine-readable registry of the headers the build pins (`vulkan-sdk-1.4.357.0`: `vk.xml`, and the valid-usage statements of `validusage.json`) and is cited by command or structure and statement number. **Neither file is in this repository**: `cmake/EngineGraphics.cmake` pins the tag and the build fetches it, so no statement number below can be checked from the tree. Each counts as **from memory** until whoever writes the code has looked it up in the fetched headers. The registry holds no prose either, and what would need the prose is marked where it stands.

**In short.**

- **Rigid meshes get structures built once**, a few levels of detail each. The level is chosen for each instance each frame on the card, and **the rasterizer draws that same level**. Picture and rays then hold the same triangles, so the shadow ray's offset stays as it is.
- **The main cost**: detail changes by whole object, so a large mesh near the eye is drawn whole at its finest level. On such a card the rasterized picture itself changes, and not only its shadows.
- **What deforms is not in those structures.** Until R446, its sun shadow comes from the cascaded maps and is multiplied with the rays' answer. R446 should build one structure a frame from the frame's own cut.
- **The first stage** is shadow rays in scenes where everything that casts is rigid, behind a switch that is off.

## What stands today

A device with ray queries alone draws the cascaded maps. The renderer asks for `cluster_acceleration_structure` beside `ray_query` in three places: `resolve_settings` and `check_availability` (`settings.cpp`) and `reference_available` (`reference.cpp`). An explicit `--shadows rt` or `--raster rt` is refused there, and `auto` becomes the maps.

`domain/gfx` has the standard path as a library. `create_blas` takes a list of clusters **on the CPU** and makes one geometry of each; every geometry is opaque, and there is no update and no compaction. `ray query: primary visibility matches the rasterized LOD cut` traces it, and `cluster acceleration structures: the cut traced through CLAS matches KHR and raster` compares the two paths. The top level already suits any device: `tlas_references.slang` writes each instance's transform from the eye, and can give an instance its mesh's static structure in place of the frame's.

Two things in the tree are most of what is needed:

- [Static structures for rigid forms](../subsystems/renderer.md#static-structures-for-rigid-forms) (R94): a rigid distance form is drawn at one fixed cut by the rasterizer and the rays alike, and its structure is built once a mesh. The traced picture stays the rasterized one, with no larger offset.
- [A reflection's far field](reflection-reach.md#the-far-field) (R260): `reflect_far_cut` takes from a mesh's cluster hierarchy every cluster with `own_error <= e < parent_error`, the mesh's cut at one error `e`, and builds one structure a mesh under a ceiling in MiB.

**Terrain levels are deformed instances**: the pool's terrain stage moves their vertices. So are swaying plants near the eye, live and windy water, and skinned or morphed bodies. Where an outdoor scene's ground is drawn as terrain levels, the ground itself is therefore among "what deforms", which is why R446 matters more to this row than its order suggests. A ground that is one plain mesh is rigid, and is then the largest rigid mesh of its scene.

## 1. What is built

### What the specification asks for at record time

| Statement | What it means here |
|---|---|
| `vkCmdBuildAccelerationStructuresKHR` takes host pointers throughout: the build infos, and for each an array of `geometryCount` ranges (`ppBuildRangeInfos-11543`) | the CPU must know, while recording, how many structures, how many geometries and how many primitives |
| `vkCmdBuildAccelerationStructuresIndirectKHR` reads **only the ranges** from device memory. `infoCount`, each `geometryCount`, the vertex and index addresses, the destination, the scratch and the maximum primitive counts stay host values (`ppMaxPrimitiveCounts-03653`) | even indirectly, the card cannot decide how many structures are built or where they go |
| The indirect form needs the feature `accelerationStructureIndirectBuild` (`-03650`) | this machine's driver reports it false (R61, [renderer](../subsystems/renderer.md)), so the form could not be tested here |
| `vkGetAccelerationStructureBuildSizesKHR` takes the maximum primitive counts from the host (`pMaxPrimitiveCounts-11612`) | a structure's memory is bought for a capacity, not for what a frame used |
| An update keeps the geometry count (`-03758`), the primitive counts (`-03769`), the index values (`-03768`) and which primitives are active (`-03663`, `-03664`) | a structure can be refitted when its vertices move, never when its cut changes |
| Indices are 16-bit, 32-bit or none (`VkAccelerationStructureGeometryTrianglesDataKHR`, `indexType-03798`) | the clusters' packed 8-bit indices are widened first, as `create_blas` does |

**From memory, to be checked in the specification's prose before a line is written**: a build reads its input buffers when it executes, so a shader earlier in the same command buffer may fill them; and a triangle whose first vertex component is NaN is inactive and is never hit.

### The options

**(a) From the frame's cut.** The cut is a list on the card. There are three ways to build from it.

- *A structure an instance, built indirectly.* The host would still fix the count, the geometries and the destinations, and the feature is missing here. **Rejected.**
- *The list read back.* The CPU would build last frame's cut, or the frame would wait for the card. A structure a frame older than the picture is the mismatch of [section 3](#3-rays-from-another-level). **Rejected.**
- *One merged structure.* A compute pass writes the cut's triangles into one buffer in the eye's frame, and one direct build covers it, with a primitive count that is a **capacity** known at record time; unused triangles are inactive. It has two geometries, opaque and alpha-tested, and a table gives each of its triangles the {instance, cluster} it came from. It is legal without the indirect feature, it is exact, and what deforms comes with it. Its cost follows the frame, but nothing is ever reused: every rigid wall is built again every frame.

**(b) Fixed structures a mesh**, the form of plan [04 §4.4](../plan/04-renderer.md#44-ray-tracing). Built once at load, shared by every instance, nothing rebuilt but the top level. There are two forms. In *(b1)* the rasterizer keeps its own cut, so the rays see another level. In *(b2)* the rasterizer draws the level the rays trace.

**(b1) is what the plan and [ADR-0025](../adr/0025-cluster-acceleration-structures.md) have; (b2) departs from both.** The plan's fallback is a structure a mesh at two or three fixed levels chosen by distance, coarser than the raster's by design, with the mismatch accepted and covered by ray bias and normal offsets, and the ADR keeps those mitigations for it. (b2) takes the fixed levels and drops the mismatch: the rasterizer follows the rays' level, and nothing has to be covered.

**(c) Both**: (b2) for what is rigid and the merged build of (a) for what deforms.

| | (a) merged, a frame | (b1) fixed, picture's own cut | (b2) fixed, one level for both |
|---|---|---|---|
| Memory follows | the frame, by a capacity | the scene's distinct rigid meshes | the same |
| Size | about 62 bytes a triangle ([E2](e2-cluster-acceleration.md#results)), plus vertices, indices, a triangle-to-cluster table and scratch | about 62 bytes a triangle of each level | the same |
| Built a frame | the whole capacity | nothing | nothing |
| A frame's other work | the fill pass, the top level | level choice, top level | level choice, top level |
| A hit names | a triangle of the merged list, then a table | level and geometry, then a table | the same |
| Same triangles as the picture | yes | **no** | yes |
| What deforms | yes | no | no |
| What it does to the picture | nothing | shadows from another level | levels change by whole object |

**Arithmetic, not measurement.** At 62 bytes a triangle, a million triangles take 62 MB. E2's two builds (7,082 triangles in 0.273 ms, 131,072 in 0.348 ms) have a slope near 0.6 ns a triangle, so a million more would take some 0.6 ms; E2 did not record the machine's state, and two points make a poor line. E2's clusters hold up to 124 triangles; what a triangle costs in sparse ones is not measured.

*What deforms, built every frame.* The forest proof of concept once asked for 124,490 cluster structures in a frame, and [the stones' page](rt-small-instances-2026-11-10.md) says these are mostly the swaying trees and understory near the eye. That is R446's load and not the rigid one. It counts 28 triangles a cluster for one tree, 41 for another and 14 for a patch of grass, and gives no mean. At 28 the frame would hold 3.5 million triangles, 216 MB and about 2 ms of build.

*What is rigid, held for the scene.* If each level has a quarter of the triangles of the one before, all levels together stay under 4/3 of the finest. The same forest's rigid distance forms are 250,832 clusters and 382 MiB as cluster structures (the same page). At E2's ratio of 2.9 to 3.3 they would be 1.1 to 1.2 GiB as standard ones; at 28 triangles a cluster, some 415 MiB. The first is past the ceiling proposed below for a 12 GB card, before any other mesh is held.

### The recommendation: (c), with (b2) first

**How a level works.** At load each rigid mesh gets errors `e_0 = 0, e_1, …`, each chosen so that its cut has about a quarter of the triangles of the one before, down to the mesh's coarsest cut. Each level is `reflect_far_cut`'s rule at that error, one bottom level with one geometry a cluster.

Each frame, before the cull, one dispatch with a thread an instance picks the **coarsest level whose error, projected at the nearest point of the instance's bounds, is within the picture's threshold**, taking the finest answer over the views. It is a pure function of the eye, with no history. The word it writes is read twice:

- the cull keeps a cluster of that instance when `own_error <= e_k < parent_error`, in place of its projected test;
- the top-level record takes the address of the mesh's structure for level `k`.

Whatever else moves a cluster's own test today stays out of such an instance's: the occlusion term of the threshold, a cluster's cross-fade, a streamed page that is not resident, a cascade's coarser cut. Foliage is also cut by a coverage error; the level's choice projects that error beside the geometric one and takes the finer answer.

**This is a second rule for a cut, beside `geometry::lod_selects`.** The tree holds the cull pass and `lod_selects` to one formula, and such an instance's cut is not that formula's. So the level's choice and the cut at a level each get one function in `domain/geometry`, mirrored by the shader and held to it by a case of the same kind as the cull test. `lod_selects` and the cull test stay as they are for every other instance.

**Why the rasterizer follows the rays.** The other way round is not available: the picture's cut is on the card and changes cluster by cluster. Section 3 has why an offset that hid the mismatch would cost the contact shadows. Within one mesh, one level is also what [one cut for every view](../subsystems/renderer.md#one-cut-for-every-view) learned: two levels of one surface in one structure shadow each other.

**What it costs.**

- *More triangles.* With a quarter between levels, an instance may carry up to four times the triangles its nearest point needs, and more at its far side. The worst case is one very large rigid mesh with the eye inside its bounds, a town in one mesh or a wide rigid ground, which is drawn whole at `e_0`. Two-pass occlusion culling can help pay: it is off under traced shadows because the structures come from the visible list, and here they do not. The nearest thing measured is R94, whose forms at one fixed, finer cut took the hardwoods view at 1600×900 from 56,510 pairs to 234,563 and its hardware raster from 0.20 to 0.47 ms ([renderer](../subsystems/renderer.md#static-structures-for-rigid-forms)). At 3840×2160, and for large meshes near the eye, it is not measured. **This is a cost on the raster side of a card whose picture is right today.**
- *A step in the picture.* A whole object changes level at once, where today its clusters change a few at a time. The change is within the threshold by construction; whether the eye sees it is the owner's to judge on a walk.
- *Memory by the scene.* The rule that the per-frame structures are sized by the frame and not the scene still holds for what is per frame. The fixed structures are **scene storage**, as the static forms are ([the pair accounting](../subsystems/renderer.md#the-pair-accounting)), and need a ceiling of their own. Proposed: the number the chain's budget would have had, a sixteenth of the device's memory between 512 and 4,096 MiB ([the budget follows the device](../subsystems/renderer.md#the-budget-follows-the-device)), since that chain is not built here. On a 12 GB card that is 768 MiB, about 13 million triangles at 62 bytes. Instances of one mesh share its structures, so the bytes follow the distinct meshes and not the instances.
- *Past the ceiling* (from stage 2 on; in stage 1 the whole scene keeps the maps) a mesh is **held with all its levels or not at all**, since the finest level is most of the bytes and is the one a near instance needs. Those whose largest instance is smallest are left out first (R260's rule), counted and logged. An instance of a mesh not held keeps the picture's own cut and is treated as something that deforms (section 5).

Two things follow for what the tree has. Rigid distance forms are rigid meshes like any other here, so R94's static structures are not built beside these. And an instance the caster policy leaves untraced (grass, by R110) needs no structure and no level while the picture is rasterized.

**The runner-up** is the merged build for everything. It keeps the picture exactly as it is and needs no ceiling by scene, for a build of every triangle every frame. If (b2)'s flight shows the extra triangles costing more than a merged build would, that is the course to change to, and R446 will have built it.

Compaction could shrink a fixed structure after its build (`VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR`, a size query, a copy in compact mode). The flag is in the engine's vocabulary and nothing uses it. By how much is not known here; it is a later saving, not part of the first stage.

## 2. What a hit names

A ray's hit gives the top-level instance's custom index, a geometry index and a primitive index. Every reader (the resolve's masked shadow loop, `hit_shade`, the bounce, reflections, refraction, the path tracer, the traced primaries) turns them into {instance, cluster} through `hit_visible_entry` and `hit_pair` in `scene.slang`, and into the picture's word through `pair_of`.

On this path the custom index is still the scene instance and the primitive index still the triangle in its cluster. The geometry index is the cluster's place **in the level's list**, so one table replaces the record-to-visible-entry table: for each mesh and level an offset, then the clusters' indices within the mesh, 4 bytes a cluster a level. The instance's level word chooses the offset.

`hit_pair` already turns "the cluster within the mesh" into {instance, cluster} for static forms and cached structures, and no reader needs a visible entry for a rigid instance, which has no pool block. So the decode changes in **one function**, behind a specialization constant, and the default's compiled shader does not change.

An alternative without a table gives each level one geometry for every cluster of the mesh, those outside the level with no triangles; the geometry index is then the cluster itself. It is simpler, but what an empty geometry costs is unknown, so the table is preferred.

**The tie rule.** The second look over the hit distance asks for every candidate at exactly that distance and keeps the larger (pair, triangle). It needs each drawn triangle to stand exactly once in the structures, which holds: one level an instance, each cluster once in it.

**Can the traced picture be the rasterized one?** Yes, to the bounds the tests already hold. Both have the same clusters, and E2 found no pixel different between the standard structures and the cluster ones on one cut. The rays against the rasterizer differed there at 8 silhouette pixels and in half a percent of ids along shared edges, and the existing case has bounds for both. **No assertion is loosened.**

**What the asserting tests do on such a card today.** There are four kinds, by reading; none has been run under such a profile, and the lists may not be whole.

- Cases that ask for `cluster_acceleration_structure` and `ray_query` skip, with a reason. Most of the renderer's do.
- Cases that ask for `ray_query` alone and then handle a refusal, such as the traced arm of `visibility_tie_tests.cpp`, also skip with a reason.
- Cases that do not ask for the cluster structures and then **require** the traced frame would fail, not skip. In `systems/renderer`: `flythrough: a frame that ran no bounce while the cache exists carries and folds none`, three places in `resolve_class_tests.cpp`, and the case of `shadow_caster_tests.cpp` about casters in records of their own, which requires that something was compared. In `systems/water`: `water_reflect_pass_tests.cpp`, `reflect_ambient_scene_tests.cpp`, `reflect_scene_tests.cpp` and `channel_light_scene_tests.cpp`. In `systems/doc_scene`: `channel_cut_gpu_tests.cpp`.
- Four traced cases of `flora_motion_tests.cpp` never ask whether the frame can be traced. By reading they would draw no shadow at all and **pass**, saying "traced". These are the worst of the four, since nothing reports them.

`reflect_scene_tests.cpp`, `channel_light_scene_tests.cpp` and `channel_cut_gpu_tests.cpp` also open the card as it is and ignore a test's device profile, so a run under the profile would not show their failure.

So the first step is one question, "can the renderer trace on this device under these settings", asked by the settings, the reference and the tests alike. No assertion is loosened by it: a case that cannot trace skips and says why.

## 3. Rays from another level

This is what (b1) would have to live with, and why it is not recommended.

A shadow ray leaves the surface along its geometric normal by one step of **the receiver's own 16-bit grid**, plus a term for float rounding ([ray-traced shadows](../subsystems/renderer.md#ray-traced)). That covers the picture's quantized positions against the structure's float ones, and nothing else. On the ruins a step is 0.06 mm on a wall and 7.8 cm on the 5 km ground, and doubling the offset there already lost contact shadows at 19,739 pixels.

If the structure is at error `e_s` and the picture at `e_p`, each surface may lie that far from the original, so the two may be `(e_s + e_p) × scale` apart, and a ray at angle θ over the surface travels that divided by sin θ before it is clear. As arithmetic: with a threshold of one pixel at 3840×2160 and a 60° vertical view, `e_p` may be 5.3 cm at 100 m, and a structure one level coarser about twice that. The "twice" assumes that the error grows with the triangles' edge length; on a smooth curved surface it can grow with its square, four times. The offset would be some 16 cm there at least, thousands of times a wall's grid step, before the angle. A contact shadow smaller than the offset is lost.

Nobody has traced such a mismatch here with shadow rays, so the offset it needs is not measured. The tree has met its neighbours twice:

- [The cascaded maps](../subsystems/renderer.md#cascaded-shadow-maps) drawn from a cut two and four times coarser than the picture's shadowed surfaces that should be lit, at up to 38,888 of 6.6 million interior pixels, in a pattern no bias predicted. At the picture's own cut the count was 0.
- The far field, which does meet a coarser copy of a reflecting pane's own mesh, needs `max(4e, 0.5 m)` over the sine (`reflect_far_self_m`). A mirror far away can afford half a metre. A shadow at a wall's foot cannot.

**The case that holds it, whichever form is built**: a closed curved rigid mesh and a heightfield under a high sun, drawn at every level and at eye distances on both sides of each change of level. No pixel whose surface faces the sun, with nothing else in the way, is shadowed. Under (b1) the same case would measure the offset needed; under (b2) it must pass with the offset unchanged.

## 4. Casters outside the picture

On the cluster path the structures hold what the cull kept, so casters the picture dropped are added back: a caster run for clusters that face away or lie outside the frustum, built non-opaque so that camera rays pass them.

A fixed structure holds the **whole level** whatever the cull said. Clusters facing away and objects behind the camera are in it already, so this path has no caster run, no caster volumes and no "non-opaque means caster" rule, and non-opaque means alpha-tested alone. The rays' masks work as they do now (`k_ray_mask_caster`, `k_ray_mask_camera`), written with the record.

One difference must be tested before primaries are traced: a camera ray can now meet the **back** of a triangle the rasterizer would have culled. On a closed mesh the front is always nearer. On an open one the traced picture could show a back face where the rasterizer shows what is behind it. Static forms have the same property today. The case is an open rigid sheet seen from behind, traced against rasterized, before `--raster rt` is allowed.

The merged build of (a) and R446 holds only what is listed, so it needs the caster run, but not the convention: it can put casters in a second top-level instance with the caster bit alone, as R140's records do.

## 5. What deforms, until R446

A deformed instance never enters these structures at its rest pose: [a wrong shadow is worse than a missing one](../subsystems/renderer.md#shadows). It can cast nothing, or cast by other means.

**Recommended: the cascaded maps, for the sun.** The maps are drawn from the instances the structures do not hold, that is what deforms and what the ceiling left out, and the sun's visibility is the rays' answer times the maps'. A light is blocked if either blocks it, so the product is right wherever each answer is 0 or 1, and at a map's soft edge it is the usual approximation. A swaying tree then casts the same shadow it casts on such a card today, while the wall beside it casts a traced one. The hybrid already asks both in one frame; its distance blend becomes a product.

**What the page promises until R446**, to be written into the renderer's page when the stage lands:

| On such a card | What a swaying tree, a terrain level, water in wind or a skinned body does |
|---|---|
| In the picture | drawn, as today |
| Sun or moon | casts by the maps, with the maps' softness and reach |
| Lamps and fires | casts nothing; rigid things do cast |
| In a reflection, in the bounce | absent |

The last line is why reflections and the bounce wait where the ground deforms: a mirror showing sky where the dunes are, and a bounce that finds no ground, are wrong pictures and not poorer ones.

**What R446 should be.** Its row asks for a fast build, a refit and a quality rebuild. A refit needs the same triangles from frame to frame, and the cut of a deforming mesh changes. The merged build of section 1 has neither problem: the deforming part of the visible list and its pool blocks go through one fill pass into one build, sized the way `RtCapacity` sizes the cluster chain, dropping whole instances past its capacity and counting them. Refit stays right for a mesh drawn at one fixed level, such as a skinned body close by.

## 6. What comes with the first stage and what waits

| | When | Why |
|---|---|---|
| Alpha-tested foliage | first stage | a masked cluster's geometry is built non-opaque and the resolve's mask loop decides it; `ClusterGeometry` needs a word for opacity, which it lacks |
| Opacity micromaps | wait | the registry ties the extension to the standard structures and not to the cluster ones (from memory, as the statement numbers are), so they should be possible, but `device_caps.cpp` reports them only beside the cluster extension and the bake is attached to cluster structures. A saving, not a need |
| Lamps' shadow rays | first stage | the same query as the sun's |
| Reflections, the bounce | third stage | they shade what they hit, so they need the decode; only where nothing that stands for the ground deforms, or after R446 |
| Traced primaries | fourth stage | need the open-sheet case, and everything drawn to be in the structures. `renderer.trace.raster_drawn_only` (R226) already rasterizes into a traced frame what the light rays leave out, and could draw what deforms |
| Reference path tracer | with primaries | it traces the frame's structures; in a scene where all is rigid it is right, elsewhere it must refuse by name |
| Streamed geometry, tiles whose meshes arrive | no stage here has them | the structures are built at load. Such a scene keeps the maps and the log says why; only an explicit request to trace it is refused, by name. A mesh that arrives would need its levels chosen and built when it is admitted, under the ceiling, and freed once no frame in flight reads them. **Until a later row does that, the large streamed worlds gain nothing from this one** |

## 7. The switch and the default

**`renderer.rt.standard`, read when a renderer is made, with three values:**

- `off`, the default. Every device draws what it draws today, and an explicit `--shadows rt` on a card without cluster structures keeps today's refusal.
- `fallback`: the path is taken on a device with `acceleration_structure` and `ray_query` and **without** `cluster_acceleration_structure`.
- `always`: also on a card with cluster structures. **For measurement and tests only.** `engine-view` takes a test's device profile only inside a test run ([apps](../subsystems/apps.md)), so without this value nobody could fly both paths on one card.

`resolve_settings`, `check_availability` and the reference ask one function, and `ResolvedSettings` says which path was taken and why, so a report names it. A card with cluster structures under `off` or `fallback` is held to its bytes: no pass, buffer or shader variant is made. A card with no ray queries resolves as it does now. Where the path is on, the rasterized picture differs from today's on the same card, since whole objects take one level; while it is off, nothing is made and nothing is paid. The tier names (`raster`, `rt`, `rt-cluster`) describe the device and stay.

The degradation sentence of `ray_tracing_degradation` changes when the first stage lands, not before. Making `fallback` the default is a later change, after the owner has seen the picture beside the cluster path's.

## 8. The cost

**Not measured.** The closing measurement:

- one card, one machine, under the GPU lock with `--wait-quiet`, release build, `engine-view --offscreen` along a camera path at native 3840×2160, reconstruction and accumulation off;
- once with `renderer.rt.standard=off` (the cluster path) and once with `always`;
- **two scenes**: one whose ground and objects are all rigid, where every stage applies, and one outdoor scene with terrain levels and moving trees. Which committed scene is wholly rigid is to be checked by its count of deformed instances, not assumed;
- by stage: `--raster hw --shadows rt` for the first two, and `--raster rt --shadows rt` with the bounce for the row's close;
- reported for both: the frame, `cull`, the raster passes, the chain, `tlas`, `trace` and `resolve` in milliseconds at the median and the 95th percentile, the pairs and triangles drawn, the structures' bytes, meshes left out, and the load's extra time.

The pairs drawn are what tells whether one level an instance is affordable. When captures of the two paths are compared with the bounce on, `renderer.gi.cache_mib=1024` and `renderer.gi.young_rays=false` are set until R500 is done; timings are not affected. If the path is far too slow even here, that goes back to the owner, as the row says. The speed on another maker's card is R64's.

**The frame timer.** The level dispatch is one zone a frame whatever the views, so the sum in `scene_renderer.cpp` ("The room the timer has for a frame's zones", T448) grows by one in the commit that adds it. R446's fill and build are two more, in theirs.

## 9. The stages

**Stage 0: one question.** "Can the renderer trace here" becomes one function for the settings, the reference and the tests. The cases of section 2 that would fail, and those that would pass without tracing, ask it, and the three files that ignore the profile take it first. *Closes on* the suites of `systems/renderer`, `domain/gfx`, `systems/water` and `systems/doc_scene` green under `ENGINE_GFX_TEST_DEVICE=VK_NV_cluster_acceleration_structure`, with every skip giving its reason, and no picture changed.

No stage's cases need a card that is not here: the profile or `always` takes the path on this machine's card. What such a run cannot show is another maker's driver and its speed, which is R64's.

**Stage 1: shadow rays over a rasterized picture, rigid scenes.** Levels built at load under the ceiling, the level dispatch, the cull's test, the references, the decode, masked geometry, the switch. A scene in which anything that casts deforms, streams in or was left out by the ceiling **keeps the maps whole**, and the log says which it was. *Closes on* cases asserting:

1. the clusters the cull keeps of an instance, with frustum, cone and occlusion tests off, are exactly the clusters of the structure its record names, at every level and on both sides of each change;
2. every hit of the masked loop names the instance, cluster and triangle that a ray cast on the CPU against the same level finds;
3. the surfaces of section 3 never shadow themselves at any level;
4. the shadow of a masked and of an opaque caster equals the cluster path's, pixel for pixel away from the shadow's edge, when both draw the same cut (`always` against `off`, the threshold small enough that the picture's own cut is the level at zero error, which is not always the leaves: a cluster simplified at no error stands in for its children);
5. an object behind the camera casts, and a cluster facing away from the eye casts;
6. a card with cluster structures draws the same bytes under `off` and `fallback`, and a card without them draws the maps' bytes under `off`;
7. a scene with one swaying tree takes the maps and names the reason;
8. a ceiling too small for the scene is respected, and names what it left out;
9. the steady frame allocates nothing.

**Stage 2: what deforms, by the maps.** The product of section 5, which makes the path useful outdoors. *Closes on* a swaying tree and a rigid post in one picture, each pixel shadowed by one alone equal to that path's own answer.

**Stage 3: reflections and the bounce**, where nothing that stands for the ground deforms. **Stage 4: traced primaries and the reference path tracer**, with the open-sheet case. The row's close, the pair of flights and the pictures side by side, comes after them. If R446 lands before stage 3, its restriction falls away.

An ADR should go with stage 1, and a status note in plan [04 §4.4](../plan/04-renderer.md#44-ray-tracing) with it. [ADR-0025](../adr/0025-cluster-acceleration-structures.md)'s standard path has "one geometry per cluster", which stays. Two things are new and depart from what both say today: the clusters are a fixed level's and not the frame's own cut, and the picture draws that level too, so the accepted mismatch and its bias and offset mitigations go.

## 10. Questions for the owner

All five are about one kind of graphics card: one that can trace rays but lacks the special support for small pieces of geometry that this machine's card has. Nothing here changes the picture on this machine's card. No cost below is measured.

1. **On such a card, may each solid object change its level of detail as a whole, instead of piece by piece?** *Recommended: yes.* Yes: traced shadows match the picture exactly, but large objects near the eye are drawn with more triangles, an object may visibly step from one level to the next, and the picture itself, not only its shadows, differs a little from today's on that card. No: the picture stays as it is, and either the shadows come from a slightly different shape, with dark patches on lit surfaces or shadows that come loose where things touch the ground, or everything is rebuilt for the rays every frame.
2. **Until moving things (trees in wind, dunes, water, people) can be traced on such a card, should they keep the older kind of sun shadow, drawn from a shadow map, beside the traced shadows of solid things?** *Recommended: yes.* Yes: they look as they do on that card today, with a softer edge than the traced shadow next to them. No: they cast no shadow at all. Either way, until question 5's work is done they cast no shadow from lamps and are missing from traced reflections.
3. **How much of the card's memory may the solid objects' tracing data take?** *Recommended: a sixteenth, 768 MiB on a 12 GB card*, the same share the tracing data has on this machine's card. A large forest may need more than that; what does not fit, the smallest objects first, keeps the older kind of shadow. A larger share leaves less out, and leaves less memory for textures.
4. **In what order should it be built?** *Recommended: traced shadows of solid things, then the older shadows for moving things beside them, then reflections and bounced light, and last the first view traced as well.* The first view is last because it is already right without rays. Putting reflections earlier would show them sooner, with the moving things missing from them.
5. **Should moving things be made traceable (row R446 of the roadmap) straight after the second of those steps, before reflections and bounced light?** *Recommended: yes.* Yes: reflections and bounced light come later, and are right outdoors when they come. No: they come sooner, but only for scenes where the ground is solid, such as rooms and streets, because the ground of the large outdoor scenes counts as a moving thing here.
