# A closed room with no light source: what is published about keeping it dark (R576)

Roadmap R576 (2026-12-28): a room the sky and the sun cannot reach, with no lamp in it, should draw black, and does not. This page is what is published about the three places light that is not there can get in: a cache's first answer where nothing is stored, the sky's share at a point, and the air drawn along a view path indoors. **Read, and derived where it says so; nothing was built, run, captured or timed for this page, and no design is chosen.** The form that is built will be a setting, off by default, judged in before-and-after pairs before any default moves, because it changes the default picture indoors.

[The closed room at noon](closed-room-at-noon.md) (R332) read every term in the code that can light a closed box and ranked them; this page does not repeat that list. It takes the three terms R576 is about and asks what others do.

## What stands today

**The bounce's first answer.** With `renderer.gi.mode` at `bounce`, a sample ray that hits a surface takes that surface's emission, its sun under one shadow ray, its lamps, and the light the cache holds there. Where the cache holds too little, `renderer.gi.hit_fallback` (on by default) stands in the open sky's harmonics times a weight that depends on **the length of the ray alone**: 0 at 1 m and under, 1 at 10 m and over, a smooth step between. A hit 3 m away takes 0.13 of the open sky, one 6 m away 0.58, whether it lies in a field or in a cellar. With the setting off, the hit reads two levels of the cache where it reads four with it on, and takes nothing where those two are empty (until R591, 2026-12-30: the levels are a setting of their own since, `renderer.gi.hit_two_levels`). The pixel's own read does the same thing one step earlier: a pixel whose cells hold no sample is lit by the open sky's harmonics whole.

**The air.** The sky's aerial table gives in-scatter and transmittance by direction and distance from the eye, and the resolve lays it over every pixel. It is built with no geometry and nothing occludes it, so a wall 5 m away in a sealed room carries the same veil as a hillside 5 m away at noon.

**Dated evidence, from another machine.** A trial reported on 2026-12-28 put a camera inside a sealed white shed by day, where the truth is black. It read a mean of 37 codes of 255 after 5 s and 23 after 30 s, and 18.8 remained with `renderer.gi.hit_fallback` off. The same trial timed a traced ask of the sky's visibility in a room at 4.56 to 4.82 ms. **All of it is another machine, another card, 1920x1080, trial shaders, one run each; it is not a measurement of this tree**, and nothing below rests on it. Its reader's guess, that the 18.8 left is the air's in-scatter drawn over an indoor pixel, was not traced.

Derived here, on whether that guess is of a possible size: 18.8 codes is 0.0064 in linear light, if the codes are plain sRGB. The closed room page estimates the air's veil at EV100 6.5 as 0.014 of white at 5 m as the table is read today, where the read grows with the square root of the distance inside the first slice, and as 0.006 for the same air read evenly. A veil of 0.0064 then answers to a path of about 1 m by today's read and of between 5 and 6 m by the even one. The shed's exposure, path and tone curve are not known here, so this says the order is possible and nothing more.

## What the row needs answered

1. **A cache's hit with nothing stored.** How is its first light given? What does it cost to seed it from what the hit can see, its own direct light and its own view of the sky, and where does each way leak?
2. **Sky visibility at a point.** Asked with a ray or stored (per cell, per probe, per texel, as a height field's horizon): what does each cost, how does each leak through a thin wall or a coarse cell, and how is each kept from lagging when a door opens?
3. **The air's light under cover.** How is the in-scatter along a view ray shadowed or cut where the path runs indoors, and at what cost?

## How each source was read

Everything was read on 2026-12-28 through a fetch and a search tool. PDFs the fetch tool saved were read as text; figures and typeset equations did not always survive that.

| Mark | Meaning |
|---|---|
| **[F]** | the text was opened and read, whole or in the parts its line names |
| **[A]** | only the abstract, the record or the project's page was read |

"Derived here" is arithmetic on this page from values marked [F] or from this tree's own.

A source whose title carries a product's, a studio's or a title's name is described instead of titled.

| Source | Host | Read | Terms, as read |
|---|---|---|---|
| Boissé, Meunier, de Dinechin, Bartels, Veselov, Eto and Harada 2023, a technical report on a two-level radiance cache, arXiv:2310.19855 | arxiv.org | [F], §2, §4 to §6 and Table 1, from its PDF | arXiv's non-exclusive licence to distribute |
| Binder, Fricke and Keller 2019, "Massively Parallel Path Space Filtering", arXiv:1902.05942, second version | arxiv.org | [F], the HTML text | arXiv's non-exclusive licence |
| Majercik, Guertin, Nowrouzezahrai and McGuire 2019, "Dynamic Diffuse Global Illumination with Ray-Traced Irradiance Fields", J. Computer Graphics Techniques 8(2) | jcgt.org | [F], §4 to §7, Tables 1 and 2, from its PDF | CC BY-ND 3.0, by its last page |
| Majercik, Marrs, Spjut and McGuire 2021, "Scaling Probe-Based Real-Time Dynamic Global Illumination for Production", arXiv:2009.10796, also J. Computer Graphics Techniques 10(2) | ar5iv.arxiv.org | [F], an HTML rendering | arXiv's non-exclusive licence |
| Bauer, Wu, Gadirov and Ma 2025, a radiance cache for path traced volumes, arXiv:2507.19718 | arxiv.org | [F], asked one question: what a miss does | CC BY 4.0 |
| Ward 1994, the indirect calculation's chapter in a lighting simulation system's paper | floyd.lbl.gov | [F], that chapter | none stated on the page |
| Gautron 2020, "Real-Time Ray-Traced Ambient Occlusion of Complex Scenes using Spatial Hashing", SIGGRAPH Talks | history.siggraph.org | [F], whole, from its PDF | ACM's notice: personal or classroom copies, all else by the author |
| Wright 2015, "Dynamic Occlusion with Signed Distance Fields", Advances in Real-Time Rendering in Games, SIGGRAPH | advances.realtimerendering.com | [F], whole, slides and notes | none stated |
| Patry 2021, a talk on an open world's lighting and haze, Advances in Real-Time Rendering in Games, SIGGRAPH | advances.realtimerendering.com | [F], the sections on sky visibility, leaking and haze | a copyright line of its publisher's, 2021 |
| Snyder and Nowrouzezahrai 2008, "Fast Soft Self-Shadowing on Dynamic Height Fields", Eurographics Symposium on Rendering | microsoft.com | [F], abstract, method and results, from its PDF | © The Eurographics Association 2008 |
| Stewart, "Fast Horizon Computation for Accurate Terrain Rendering" (no year in the text; its newest reference is of 1996) | research.cs.queensu.ca | [F], method and results, from its PDF | none seen |
| Kontkanen and Laine 2005, "Ambient Occlusion Fields", I3D | users.aalto.fi | [F], method and results, from its PDF | none seen in the text |
| Sloan, Tranchida, Chen and Kavan 2013, "Ambient Obscurance Baking on the GPU", SIGGRAPH Asia | users.cs.utah.edu | [F], from its PDF | the authors' version, for personal use, not for redistribution |
| Schied, Peters and Dachsbacher 2018, "Gradient Estimation for Real-Time Adaptive Temporal Filtering", Proc. ACM CGIT 1(2) | momentsingraphics.de | [F], §3 to §5, from its PDF | the authors' version, for personal use, not for redistribution; rights licensed to ACM |
| Bavoil, Liu, Shirley and McGuire 2018, "Hybrid Ray-Traced Ambient Occlusion", a poster, High Performance Graphics | highperformancegraphics.org | [F], whole | none stated |
| Crassin, Neyret, Sainz, Green and Eisemann 2011, "Interactive Indirect Illumination Using Voxel Cone Tracing" | research.nvidia.com | [A] | personal or classroom copies, by its page |
| Wronski 2014, a talk on fog in a volume aligned with the view, Advances in Real-Time Rendering in Games, SIGGRAPH | www.advances.realtimerendering.com | [F], slides and notes, from its PDF | none seen in the text |
| Yusov 2013, "Outdoor Light Scattering Sample Update" | intel.com | [F], method and results; its listings were not used | © 2013, all rights reserved |
| Hillaire 2020, a talk on a sky's and its clouds' rendering, Physically Based Shading course, SIGGRAPH | blog.selfshadow.com | [F], the slides on the aerial volume and on shadows | none seen |
| Wyman and Dai 2013, "Imperfect Voxelized Shadow Volumes", High Performance Graphics | research.nvidia.com | [F], method, results and limits, from its PDF | none seen |
| Chen, Baran, Durand and Jarosz 2011, "Real-Time Volumetric Shadows using 1D Min-Max Mipmaps", I3D | groups.csail.mit.edu | [A], the project's page | none stated |
| Baran, Chen, Ragan-Kelley, Durand and Lehtinen 2010, "A Hierarchical Volumetric Shadow Algorithm for Single Scattering", SIGGRAPH Asia | groups.csail.mit.edu | [A], the project's page and its erratum | none stated |
| Bruneton 2017, the documentation of a precomputed atmosphere | ebruneton.github.io | [F], the documentation page | none stated on the page |

**Not opened, and pinning nothing.** Refused: Timonen's dissertation on height field light transport (doria.fi, 403), Bruneton and Neyret 2008 (hal.archives-ouvertes.fr, a bot check), the Eurographics library (diglib.eg.org, 403), an article at research.tudelft.nl (403). Never answered: Klehm, Seidel and Eisemann 2014 on filtered single scattering (publications.graphics.tudelft.nl, no connection in three asks). Longer than the tool reads: McGuire, Mara, Nowrouzezahrai and Luebke 2017 on light field probes, Halen, Brinck, Hayward and Bei 2021 on surfels, Engelhardt's dissertation of 2013, the papers behind the two [A] rows of 2010 and 2011, and Crassin's.

## 1. A cache's hit with nothing stored

### What each published way gives the first hit

| Way | First light | Cost as published | Where it goes wrong |
|---|---|---|---|
| Light the hit itself, then store (Boissé et al. 2023, §2.2) **[F]** | The cell is filled with the hit's own direct light: lights resampled, one shadow ray for the one kept, the environment counted among the lights. Before that, if the hit was on screen last frame, last frame's lit pixel, which carries the bounce | One shadow ray a hit. The indirect light takes 1.9 to 3.4 ms at 1080p on two 2020 cards (Table 1), its rays 0.13 to 0.68 ms of it, at a fraction of a sample a pixel; with direct light, 3.5 and 4.2 ms in two scenes (its first figure) | The reused pixel exists only for what was in view, which the authors call a loss in interiors |
| Light the hit, add last frame's probes (Majercik et al. 2019) **[F]** | The hit's direct light plus the irradiance the probes held a frame ago. By this page's reading a probe that has seen nothing gives nothing, so the bounce starts dark and grows | No ray beyond those that light the hit directly. 32 x 8 x 32 probes at 64 rays is 524,288 rays a frame (derived here), at 1.62 billion rays a second for that count on an RTX 2080 Ti | The bounce arrives some frames late. The authors saw it most in a still scene from a still camera and did not notice it while the view, the light or the scene moved; where visibility changes suddenly, light can seem to run in or out |
| Converge a new store before anyone reads it (Majercik et al. 2021) **[F]** | A probe that wakes traces many rays in one frame with no history, and only then contributes | A burst; the authors give no count | A cost that comes with the camera's motion |
| Read a coarser level or a neighbour (Binder et al. 2019; Boissé et al. 2023; Gautron 2020) **[F]** | Below a threshold of samples, the mean of a coarser cell or of the cells round it | Reads only. Binder et al.: about 3 ms to filter one incoherent hit a pixel at 1080p on a Titan V. Gautron writes each ray to the cell and to three coarser ones | A coarser cell spans more walls: the authors call the leak the price of the averaging, and it grows with the cell |
| Continue the path (Bauer et al. 2025, for volumes) **[F]** | A miss in the cache is no answer; the path goes on as if there were no cache | The rest of a path for each miss | Noise where the cache is empty |
| Compute the value where it is missing (Ward 1994) **[F]** | A few hundred rays from the point, stored for the next asker | A few hundred rays an entry | An offline renderer's price |
| Give nothing | Black | None | Dark until the cells fill. Boissé et al. found their empty probe cells darkened the picture, and filled them with the mean of the probe's filled ones **[F]** |

**Nobody read here lights an unknown hit by how far away it was.** Each way above gives the hit something measured at that point, near it, or in the past, or gives it nothing. The nearest thing is the mean of a probe's filled cells, and those are measured directions from the same place. That is the absence of a source, not a proof: seven ways were read.

**What a hit can see is two asks.** Its direct light is one ray to a light, which the engine already traces for the sun. Its sky is the second. Boissé et al. put the environment in the same draw as the lamps, so one ray answers one of the two and the noise is shared **[F]**. A separate ray costs one more a hit and keeps them apart.

### Where the walls leak in a cell

| Cause | Mend as published |
|---|---|
| A thin wall with both faces in one cell | The normal in the key (Binder et al.; Gautron, in three steps a component) **[F]**. That this parts a thin wall's two faces is this page's reading; neither gives it as the reason |
| A bright side and a dark side in one cell, reached by rays shorter than the cell | One more bit in the key: whether the ray was shorter than the cell (Boissé et al., §2.2.2) **[F]**. They found leaks mainly there |
| A neighbour or a coarser level across the wall | None beyond a finer cell or the facing test **[F]** |

The engine's key already holds the facing (six faces), so a wall's two sides do not share a cell. Two floors, or two surfaces of like facing on either side of a wall, still can.

## 2. Sky visibility at a point

### Asked with a ray

| Source | What was asked | Cost as published | Derived here |
|---|---|---|---|
| Gautron 2020 **[F]** | 10 rays a pixel into a hashed cell, up to 1,000 a cell; 1080p, Quadro RTX 8000 | First frame 8.3, 30.5 and 14.3 ms for three scenes of 50 to 307 million polygons, the ray part 6.1, 26.1 and 12.5 ms; 1.6 to 2.5 ms while moving | 20.7 million rays in the first frame, 0.8 to 3.4 billion a second. **The interior is the slowest of the three** |
| Bavoil et al. 2018 **[F]** | 1 or 2 rays a pixel against the scene, or against the depth buffer; 1080p, Titan V | Two scene rays 6.4 ms in a living room, 13.0 ms in a street; one scene and one screen ray 5.8 and 7.5 ms; two screen rays 1.5 and 0.8 ms | 4.15 million rays, 0.32 to 0.65 billion a second, on a card with no ray hardware |
| Wright 2015 **[F]** | 9 cones a point through distance fields, reach 10 m by default, at an eighth of each dimension; 1080p, a 2012 card | 3.44 ms, of which 1.97 ms is the cones; 3.7 ms on a 2013 console | 129,600 points and 1.17 million cones if the same share were taken at 3840x2160 |
| Crassin et al. 2011 **[A]** | Cones through a voxel octree | 25 to 70 frames a second for two bounces | none |

Two readings matter for a room. **A reach is not a sky ask.** Wright's 10 m and any occlusion with a radius answer "is something near", so a hall wider than the reach reads open. A sky ask has to run to the sky, and in a closed room it ends at the first wall. Whether that makes it cheap is not measured here; of Gautron's three scenes the interior was the slowest. **The first hit is enough**: visibility needs no material and no nearest hit, so it is the engine's shadow query and not its bounce query.

### Stored

| Store | What is kept | Size | Thin walls and coarse cells | When a door opens |
|---|---|---|---|---|
| **A world cell** (Gautron 2020) **[F]** | One openness a cell, in the key's facing | The cell's own | As section 1 | A number that steps at every change of the scene is part of the key, so every old cell is left behind at once and no ghost can remain; everything is then paid again as a first frame |
| **A probe, traced** (Majercik et al. 2019, 2021) **[F]** | Irradiance at 8 x 8, and the mean distance and its square at 16 x 16 | The two distances at 16 bits are 1 KiB a probe, 8 MiB for 8,192 probes (derived here, no border) | A probe behind a wall is weighed down by the chance that its mean distance reaches the point; the point is pushed off its surface along the normal and the view; a probe with over a quarter of its rays on back faces, and one of those close, is moved. Too few probes still leak a little, by the authors' own pictures | A history kept at 0.85 to 0.98 a frame; see below |
| **A probe, baked** (Patry 2021) **[F]** | Sky visibility as spherical harmonics of degree 2, one channel, and a second set for the sky's bounce; 16 x 16 x 3 probes a 200 m tile, denser meshes of probes in towns | 9 numbers a probe; the full transfer matrix was about 9 times the memory and was refused | Cones, planes and maps of occlusion a probe were all tried and none was enough for thin-walled houses. What shipped is **declared**: a probe is inside or outside, a surface carries a mask from 0 to 1, and the weights are taken from the matching probes | It does not. What can move is left out of the bake |
| **A vertex, baked** (Sloan et al. 2013) **[F]** | Obscurance at each vertex, to dim ambient light where outside becomes inside | One number a vertex | For moving things, 8 x 8 x 8 samples a region with a bit for "inside a wall", those bits left out of the fit, and points that see many back faces dropped | It does not |
| **A field round an object** (Kontkanen and Laine 2005) **[F]** | The object's occlusion as a function of distance, by direction | 97,104 bytes at 32 x 32; 500 frames a second for one cube, 16 for twenty | Inside the object's hull it is a rough constant, so by this page's reading a house seen from inside is the case it cannot answer | The object moves with its field; a door would be an object |
| **A distance field** (Wright 2015) **[F]** | The distance to the nearest surface, a volume a mesh, and a camera-centred stack of four 128³ volumes | 240 KB for a 50³ mesh, about 300 MB a level | A wall thinner than a texel needs one negative texel inside it or it is not there; the camera's volume is wrong near surfaces, so the mesh's own is read first | Only the changed part is rebuilt, near 0 on average and 7 ms at a teleport |
| **A height field's horizon** (Snyder and Nowrouzezahrai 2008) **[F]** | The highest blocking angle in each of 16 to 32 directions, found each frame from a pyramid | 1,024² points at 2.48 frames a second and 256² at 57, on a 2007 card, whatever the terrain | A height field has one height, so it knows a roof and not what is under it: by this page's reading a porch, a room with a window and a vault all read as buried | Recomputed each frame |
| **The same, computed once** (Stewart) **[F]** | 64 sectors a point | 2.9 hours for 915,800 points on a 166 MHz machine, against 33 days by brute force; 58.6 MB at a byte a sector (derived here) | The same | It does not |

### How each is kept from lagging

A store that averages is late by its memory. Derived here, the frames for an old value to fall to 5 % after a door opens:

| Memory | Frames to 5 % |
|---|---|
| history kept at 0.85 a frame | 18 |
| history kept at 0.98 a frame | 148 |
| a mean over 16 frames | 46 |
| a mean over 256 samples | 765 samples |

The last two are the engine's own bounds on a cell. What is published to shorten it:

- **A large change drops the history where it is seen.** Majercik et al. 2021 cut the kept share by 0.15 where a texel changes by more than 25 % of the maximum value, and to nothing above 80 % of it; the paper does not say what the maximum is, which matters in a dark room, where every value is small. They do this for irradiance only: the same rule on visibility was too unstable **[F]**.
- **The scene says so.** The same authors, when a large object moves, halve the irradiance history for 10 frames and the visibility history for 7 **[F]**. A door is such an object, and the host knows it moved.
- **Re-ask a few old samples.** Schied et al. 2018 shade one pixel in nine of last frame again with the same random numbers; the difference is the change and not the noise, and the history is dropped where it is large. Under 1 ms of a filter under 2 ms at 1080p on a Titan Xp **[F]**.
- **A key that changes with the scene** (Gautron, above).

Wright's talk keeps four frames of history and reports that it is late where something has just moved away **[F]**.

## 3. The air's light under cover

In-scatter along a view ray of length d is a sum of two parts, in this page's notation:

  I(d) = ∫₀ᵈ T(s) · σ(s) · [ p(θ) · E · V(s) + M(s) · O(s) ] ds

with T the transmittance back to the eye, σ the scattering, p the phase function, E the sun outside the air, V the sun's visibility at s (0 or 1), M what has scattered more than once, and O how open s is to the sky. The table the engine reads sets V and O to 1. In a sealed room both are 0 everywhere and I is nothing.

| Way | V | O | Cost as published | Where it goes wrong |
|---|---|---|---|---|
| **March the shadow map, keep two numbers** (Yusov 2013) **[F]** | The lit length and the distance to the first lit point, then two reads of the scattering table | Left at 1, on purpose: outdoors most of a ray sees the sky | March 1.6 ms against 2.55 ms for the full integral, the frame's shafts 10.0 against 11.3 ms, at 1280x720 on a 2013 integrated GPU. Adding the many-times scattered part to the full integral cost 1.1 ms; with the tables, cutting it or leaving it whole made little difference | **Its reason for leaving O at 1 fails in a room**, where no point sees the sky. Its author reports a false glow towards a hidden sun, and faults where the table's values are far from linear between entries |
| **The lit length alone** (Bruneton and Neyret 2008, as Yusov describes it; not opened) | One number, taken from the eye outward | the same lit part | none read | Too bright where the eye is in shadow and the lit part is far: a room with a view. Bruneton's 2017 documentation of the same model leaves the shadow algorithm out **[F]** |
| **A volume aligned with the view** (Wronski 2014) **[F]** | One shadow lookup a cell, from reduced cascades | A constant ambient | 160 x 90 x 64 or 128 cells to 50 or 128 m, about 1.1 ms, density and lighting 0.43 ms of it, the same at any screen size; the text names no machine beside the figure | Its author found no ambient too dark in shade, and names stored harmonics as the way on. The maps' own leaks did not show in fog |
| **The same, with both terms** (Patry 2021) **[F]** | The sun's shadow, on the forward-scattering part (the haze) | The stored sky visibility's mean, on the even-scattering part (the air), with a map of what rain can reach for interiors | 128 x 64 x 64 cells from 0.1 m to 100 km, about 0.5 ms on a 2013 console | The map from above has a height field's blindness; the slides do not give its size or say how it is read |
| **Shadow in the sky's own tables** (Hillaire 2020) **[F]** | Clouds' shadow stored in the sky's and the aerial tables, or marched a pixel with jitter | none | No figure | The tables' resolution must be tuned by content. The slides show clouds and hills, not rooms |
| **Shadow volumes in the light's own grid** (Wyman and Dai 2013) **[F]** | Bits along each light ray | none | About 0.4 ms to scan one 128³ grid; 19.5 to 43.8 ms a frame for a soft light of many parts | Needs denser geometry to stop leaks, and an offset of one to two and a quarter cells against aliasing |
| **Hierarchies over the shadow map** (Baran et al. 2010; Chen et al. 2011) **[A]** | The lit intervals of a ray, found by a tree | none | 55 frames a second in Chen et al.; 17 to 120 times a march on a CPU in Baran et al. | Single scattering; one even medium in Baran et al. |

Two findings hold across the table. **The two parts are cut by two different things**: in this page's equation, sunlight scattered once by the sun's visibility, and the rest by openness to the sky. Only Patry's talk uses both cuts, and it divides the light by what scatters it, haze or air, and not by how often it scattered, so the sunlight that the air itself scatters once is cut there by openness. And **a lit stretch is cheap once its ends are known**. Derived here for this engine: its table is cumulative from the eye, so the light of the stretch from a to b as the eye sees it is I(b) − I(a), one read more than today, with no change to the table. What costs is finding a and b.

The table's step limits that. Its first slice ends at 31.25 m, so in a room every distance falls inside one slice, and [the closed room page](closed-room-at-noon.md) already finds that slice read 2.5 times too bright at 5 m (0.40 of it against 0.16). That fault scales the veil today. It also bears on the stretch above: until it is mended, I(b) − I(a) takes too much away for a covered stretch near the eye.

## The models compared

| Question | Model | Inputs | Right in a sealed room | Right by a window or a door | Follows a door | Rays |
|---|---|---|---|---|---|---|
| 1 | The ray's length (today) | length | no | by chance | no memory to lag | 0 |
| 1 | Nothing | none | yes | dark at first | yes | 0 |
| 1 | A coarser level or a neighbour | stored cells | if they are inside too | blurred across the wall | as late as they are | 0 |
| 1 | The hit's own view of the sky | the frame's structures | yes, where the structures hold the roof | yes, noisy | at once at the hit; in the picture, after the cell's memory | 1 an unlit hit |
| 1 | Continue the path | the structures, materials, lights | yes, where the structures hold the roof | yes, noisier | at once at the hit; in the picture, after the cell's memory | 2 or more an unlit hit |
| 2 | A cell's openness | the cell's rays | yes, once sampled | yes, at the cell's size | after its memory | 0 to 1 a sample |
| 2 | A probe grid | its own rays | by its distances, not surely | at the grid's spacing | after its memory | its own |
| 2 | A height field's horizon | a top surface | yes, under any roof | **no: reads as buried** | at its rebuild | 0 |
| 2 | A declared inside | an author's mark | yes | by the author's mask | no | 0 |
| 3 | The pixel's openness on the whole path | what the surface holds | yes | wrong both ways, below | as the surface's | 0 |
| 3 | A march of the two terms | V and O along the ray | yes | yes | at once | N a ray |
| 3 | A view volume of the two terms | V and O a cell | yes, but for a cell across a wall | at the cell's size | after its memory | 1 or 2 a cell |

The pixel's openness on the whole path fails in two ways that can be named without a picture. An eye outside looking in at a dark wall loses the air of the sunlit yard between. An eye inside looking out at a bright hill keeps the air of the room, which is small, since the room is short.

## What the engine should take

Published values, for whichever form comes to use them. The table chooses no form.

| Name | Value or range | Unit | Source |
|---|---|---|---|
| What two published renderers light an unlit hit from | its own direct light, in one of them with the environment in the same draw | | Majercik et al. 2019; Boissé et al. 2023 |
| Rays to light a hit directly | 1 | ray a hit | Boissé et al. 2023 |
| The key's extra bit | ray shorter than the cell | yes or no | Boissé et al. 2023 |
| History kept, irradiance in probes | 0.85 to 0.98 | share a frame | Majercik et al. 2019 |
| Change that trims history, and that drops it | 25 and 80 | % of the maximum value, which the paper does not define | Majercik et al. 2021 |
| History cut when a large object moves | half, for 10 frames (irradiance) and 7 (visibility) | | Majercik et al. 2021 |
| Back faces that say "inside a wall" | over 25, and a close one | % of a probe's rays | Majercik et al. 2021; Wright 2015 uses 50 % for a distance field's sign |
| Sky visibility's form in a store | harmonics of degree 2, one channel | 9 numbers | Patry 2021 |
| Directions of a horizon | 16 to 32, 64 | | Snyder and Nowrouzezahrai 2008; Stewart |
| Samples of old light re-asked to see a change | 1 in 9 | pixels | Schied et al. 2018 |
| View volume | 160 x 90 x 64 to 128; 128 x 64 x 64 | cells | Wronski 2014; Patry 2021 |
| What cuts the haze's light, and the air's | the sun's shadow; the sky visibility's mean | | Patry 2021, a split by what scatters and not by how often |

**No figure was found for**: how black a sealed room must be; how many rays an unlit hit's sky needs before a cell is worth reading; how thick a wall must be for a probe's distances to hold it (both probe papers leave it unsaid); the cost of a sun ray a cell of a view volume on ray hardware; how far a view ray must be covered before its air may be cut. This page proposes none of them.

**What should be measured**, at native 3840x2160 with traced primaries and shadows, the bounce on, reconstruction and accumulation off, on a quiet machine:

- in a sealed box with no lamp: the frame's mean with each of the three terms out in turn (the hit's fallback, the pixel's lean on the harmonics, the air), which is what would name the sources of the light on this tree; `gi_dark_room_tests.cpp`, built and not run on a card, reports that at 320x180, each of the three out alone by a bit of `renderer.debug.dark_room_terms` with a hit's ladder kept at four levels, and all of them out together with the open sky's ambient, which it asserts is black with the bounce off at EV100 6.5 and reports as a finding where the cells hold light with it on;
- the share of sample hits that read a cell under its floor, at a cut, at 1 s and settled, indoors and in the forest: every ray count below is scaled by it;
- the frames a room takes to brighten when a door opens and to darken when it shuts;
- the pass's time for each form that is built, with the setting off and on in the same run;
- until R500 is closed, a capture taken to be compared pins `renderer.gi.cache_mib=1024` and `renderer.gi.young_rays=false`, since at the defaults the picture depends on the order the card's threads arrive. A timed run of the default pins neither, because both change the bounce's work: with the second off, the sample rays are one pixel in five and none go to young cells.

The reference path tracer cannot judge the air: it lays the same uncut table over its picture. In a sealed box the truth is known without it.

## What the engine already has

Facts read from the code at `d0d0be6a4`; nothing is judged here.

| Part | Where |
|---|---|
| The setting and its default | `systems/renderer/src/settings.cpp`, `renderer.gi.hit_fallback`, true |
| The weight by the ray's length: 1 m, 10 m | `domain/gfx/include/domain/gfx/gi_cache.h`, `gi_openness`, `k_gi_open_near_m`, `k_gi_open_far_m`; `gi_cache.slang` mirrors it |
| Where a hit takes it, and the cache's read over it | `domain/gfx/shaders/gi_update.slang:324-344`, `gi_bounce` |
| The floor under which a read is mixed with the stand-in | `gi_cache.h`, `gi_confidence_weight`, `k_gi_read_floor` |
| The sun's shadow ray at a hit, the hit's lamps | `gi_update.slang:278-303` |
| The pixel's read, and its lean on the open harmonics | `domain/gfx/shaders/material.slang:1546-1574`, `scene_ambient` |
| A prior that is a surface's own: a crown's shade on its foliage | `gi_update.slang`, `gi_surface_crown`; [crown shade](crown-shade-grounding.md) |
| The key: position cell, 9 levels from 25 mm, 6 facings, and a crown's own for foliage; 32 bytes a cell | `gi_cache.h`; [renderer](../subsystems/renderer.md) |
| A first-hit query against the frame's structures | `shadow_ray_blocked`, the shadow rays' own |
| What those structures hold | the frame's cut, its shadow casters, and a shell round the eye: `renderer.gi.shell_m`, 24 m by default (`settings.cpp:794-798`), or the reflections' `renderer.reflect.shell_m`, 32 m, where a scene has a surface that mirrors or lets light through and that is the larger |
| An openness by fixed directions, at build time | `geometry::openness_at` ([geometry](../subsystems/geometry.md)); cover's `sky`, 32 directions within a radius ([cover](../subsystems/cover.md)) |
| The aerial table: 64 x 32 x 32, slices to 32 km by the square | `domain/gfx/shaders/sky.slang:445-478`, `sky_aerial` |
| Where the air is laid on a pixel | `domain/gfx/shaders/visibility_resolve.slang:3265-3284`, left out where the eye is in water; also the water's march and mirrors, refraction, the path tracer and the medium |
| A view volume, when a medium is on: the sun by cascades, the ambient uncut | `systems/volumetrics/shaders/medium.slang`, `medium_cascade`, `ambient_at` |

Two consequences, by reading. A sky ask at a hit past the shell and outside the frame's cut meets no geometry, and so reads **open**: a large hall's far roof can be missing from the structures. And a cell that averaged a room's first, falsely lit samples holds them for its memory after the stand-in is gone, which would fit a room that dims from 5 s to 30 s; that was not traced.

## The candidate forms

**None is chosen.** Each would be a setting, off by default. The counts are derived here for one frame at native 3840x2160 (8,294,400 pixels) from the engine's own budget: at most 2,000,000 sample rays (`renderer.gi.rays_per_frame`). By default 921,600 of them are one pixel in nine (`gfx::gi_trickle_stride`), and the rest may go to pixels whose cells hold few samples (`renderer.gi.young_rays`) and to the directions round the eye. A room the cache has not yet filled is such cells, so the whole budget is the bound to read. A cold frame, the first one or a cut, records 32 more such passes before its own (`renderer.gi.preroll`), each with that budget, so there a bound "a frame" is up to 33 times itself, and there the most hits are unlit. **No form has been timed on any machine by this work: every row is NOT MEASURED.**

**For the hit with nothing stored**

| Form | What it does | Extra rays a frame | Leaks and lags | |
|---|---|---|---|---|
| **H0** | `renderer.gi.hit_fallback` off: two levels read and not four, and nothing under them | 0 | None beyond the two levels' own; dark until the cells fill, as it was before the stand-in. Set against another form it changes two things at once, unless the levels read are held. Since R591 (2026-12-30) the setting is the fallback alone, four levels read; `renderer.gi.hit_two_levels` beside it is this row as written | NOT MEASURED |
| **H1** | The hit asks the sky: one first-hit ray, cosine about its normal, the harmonics where it escapes and nothing where it does not | One an unlit hit: at most 2.0 million times the share of hits that are unlit; a cold frame as above | A far roof missing from the structures; one ray is a yes or a no, so the noise goes into the cell | NOT MEASURED |
| **H2** | One ray drawn between the sun, the lamps and the sky | 0 over today's sun ray | More noise in the sun's part, which has a ray of its own today | NOT MEASURED |
| **H3** | The openness a coarser level measured, in place of the length | 0; one number more in a cell, or a miss count from the rays already traced | A coarse cell across a wall; nothing to read where every level is empty, so it needs H0 or H1 under it | NOT MEASURED |
| **H4** | Continue the path one more hit | Two an unlit hit (the ray and its sun): at most 4.0 million times the same share; a cold frame as above | None by walls; a far roof as H1; the most noise | NOT MEASURED |

**For the sky's visibility where a pixel or the air asks**

| Form | What it does | Extra rays a frame | Memory (derived here) | Leaks and lags | |
|---|---|---|---|---|---|
| **V1** | A ray a pixel | 8.29 million; 2.07 million at one pixel in four | A history a pixel | None by walls; its history's lag | NOT MEASURED |
| **V2** | A ray for a pixel whose cells are empty, and only there | 8.29 million times the share that are, which is not known here | 0 | As H1 | NOT MEASURED |
| **V3** | The openness kept in the cell, from the cache's own rays | 0 | 4 bytes on a 32-byte cell is an eighth more; 0 if it fits a spare field, not checked | The cell's | NOT MEASURED |
| **V4** | Probes round the eye with distances | 524,288 for 8,192 probes at 64 rays; 65,536 with an eighth updated a frame | 8 MiB of distances, 147 KB of harmonics at 16 bits | A thin wall by its distances, and not surely | NOT MEASURED |
| **V5** | A horizon over the scene's top surface | 0 | 16 MiB for 1,024² points at 16 directions, a byte each | Reads a porch as a cellar | NOT MEASURED |
| **V6** | An inside an asset declares | 0 | A region a room | As good as its author's mark; it says nothing of a door that opens | NOT MEASURED |

**For the air under cover**

| Form | What it does | Extra rays a frame | Leaks | |
|---|---|---|---|---|
| **A1** | The whole path's in-scatter times the surface's openness (V3, or the cache's own ratio) | 0 | Loses the sunlit yard's air on a dark doorway | NOT MEASURED |
| **A2** | The covered stretch from the eye: the first lit distance by N first-hit rays to the sun along the view ray, then I(b) − I(a) | 8.29 million a step: 33.2 million at 4 steps, 8.29 million at 4 steps on one pixel in four | Between steps; the sky's part follows the sun's, which is wrong in open shade; takes too much from a view out of a room until the first slice is read evenly | NOT MEASURED |
| **A3** | A view volume holding both terms: a ray to the sun and one to the sky a cell | 921,600 cells at 160 x 90 x 64 is 1.84 million; 2,073,600 cells at 240 x 135 x 64 is 4.15 million; either one an eighth a frame is an eighth of it | A cell across a wall; its history's lag | NOT MEASURED |
| **A4** | The eye's own cover: a fixed set of rays from the eye once a frame, cutting the air up to the surface where the eye is inside | The set's size: 64, as an example count | One answer for the frame: wrong through a window, and it steps at a door | NOT MEASURED |

For scale only, and on neither this card nor this tree: the trial's traced ask of the sky took 4.56 to 4.82 ms at 1920x1080, a quarter of this page's pixels, on another machine and card, in trial shaders, one run each; its ray count was not reported, so it cannot be set against a row.

What the forms share: H1, V2 and V3 are one ask in three places, and whichever openness is built for the surface is what A1 and A3's second ray would read. The forms are general: none asks who made a room.

## What is not known

- **What the 18.8 is.** The trial guessed the air. The pixel's own lean on the open harmonics, a missing roof and a lit cell's memory are not excluded by anything read here.
- **How many hits are unlit** in a settled room, on which H1's cost turns.
- **Whether the probes' distances hold a shed's wall.** Majercik et al. 2019 claim no leaks and show a closed room lit through a door, and neither of their papers speaks of a wall's thickness. Patry's talk says occlusion kept with a probe was tried and was not enough for thin walls. The two were not tried on one scene, and neither gives this case.
- **What happens past the shell**, where the structures may hold no roof.

A second reading should look for: McGuire et al. 2017 and Halen et al. 2021 in a form that opens, for a surfel's or a probe's first light; Bruneton and Neyret 2008 on the lit length in its own words; Klehm et al. 2014 for a filtered march's times; Timonen's work on a height field's horizon by sweeps; any measured cost of a sun ray a cell of a view volume on ray hardware; and any published treatment of the many-times scattered part indoors, where one talk was found and it gives no detail.
