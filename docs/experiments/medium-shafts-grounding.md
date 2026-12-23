# Shafts in the medium under traced shadows: the grounding (R465, 2026-12-23)

What a shaft of sunlight in haze is, how wide its edge is, the published ways to shadow a volume at less than a ray a cell, and the form chosen for the medium's froxels with its arithmetic. **Nothing on this page was measured**: no frame was drawn and no time was taken. The counts are arithmetic over a stated camera. The rules that follow are the subsystem page's ([Shafts under traced shadows](../subsystems/volumetrics.md#shafts-under-traced-shadows)).

## What a shaft is

Haze scatters a small share of the light that crosses it. A pixel looking through it sees, beside the dimmed surface behind, the sum along its ray of the light each metre of air scatters towards the eye: the extinction there, times the albedo, times the phase function at the angle between the sun and the ray, times the sun's light that reaches that metre, dimmed by the air between it and the eye ([the scattering model](../subsystems/volumetrics.md#the-scattering-model) has the form this module integrates). Where something stands between a stretch of the ray and the sun, that stretch scatters none of the sun's direct light. A **shaft** is the difference between neighbouring pixels whose rays cross different lengths of lit air. It is not a thing in the air but an edge of shadow seen from the side.

So three things decide whether one shows:

- **How much air is lit**, against how much light comes from elsewhere. The sky's light and the light scattered more than once fill the shade, and the shaft's contrast is the direct sun's share of the whole. In the medium's model that share is `phase × V` beside `k_dust_multiple / 4π` and the ambient.
- **The angle to the sun.** The haze's phase function (Henyey and Greenstein's with g 0.75, as the subsystem page grounds it) scatters towards the sun's side: 0.065 per steradian at 53° from the sun and 0.0116 at 110°, the arithmetic of its closed form. The same shaft is nearly six times as bright looking up-sun.
- **The optical depth across the shaft**: with a few hundredths of an extinction length across it there is nothing to see.

**The edge has a width.** The sun is a disc: 1,919 seconds of arc at one astronomical unit, 1,887 to 1,952 over the year [1], which is 0.533°, or 9.3 thousandths of a radian. A straight edge's shadow goes from full sun to none over about `distance / 107`: 9 cm ten metres below a branch, 28 cm thirty metres below a crown. A gap smaller than that lets through a dimmed image of the disc and not its own shape. Smith, Knapp and Reiners measured what this does under plant canopies [2, the abstract's findings only]: with a gap's diameter under a hundredth of its distance, full sun is under a tenth of the exposure and the spot covers nearly six times the gap's area; at a twentieth it is about 1.2 times, with over four fifths of the exposure full sun; past that the penumbra hardly matters.

**What that means for a lattice.** A lattice of 0.25 m resolves the shafts whose widths are metres (a gap in a crown, a street's end, a doorway) and none of the finest leaf-gap streaks close to their leaves, and its own blur stands where the true penumbra would at about 25 m from the occluder. Nearer than that the shaft's edge is softer than the real one.

## The published ways

| Way | What it does | Why it is not the form here |
|---|---|---|
| A ray (or a shadow-map read) at every froxel | exact at the froxel's centre | 160 × 90 × 64 is 921,600 rays a view a frame, and the froxels turn with the view, so their centres slide over the shadow's edges in a slow turn |
| Fewer samples along the view ray, chosen in epipolar space: the light in the air varies slowly along the lines that point to the sun in the picture and sharply across them [3, 4] | few samples a picture | per view and per frame, tied to the picture; the lines move with every turn |
| A shadow map turned into epipolar rows and a tree or a min-max pyramid over each, whose lit segments are found at once [4, 5] | exact for a height field seen from the light | a second description of the scene beside the frame's own structures, for each view. The project page of [5] lists a patent on its technique, so nothing of it is used |
| A share of the froxels a frame, and the last frames' reused | cuts the rays by the share | what is reused is a view's froxel, resampled as the view turns; the row asks for nothing that crawls |
| A coarse volume of visibility kept in the world | the points do not move with the view, any number of views reads one | **the form chosen** |

A 2023 paper on a world-space shadow grid shared by froxels [6] is by its title and the search engine's one sentence the nearest to the last row. Its server refused the page, so it is **not read**, and nothing here is taken from it.

The nesting is the geometry clipmap's idea: regular grids of one size about the viewer, each twice the spacing of the last, refilled at the rim as the viewpoint moves [7].

## The form

**A few nested lattices of points round the eye, each fixed in the world, one bit a point: whether the ray from it to the sun's middle is blocked.** The froxel's fill reads it in place of the cascaded maps' term. Defaults: 64 × 64 points a slice, 32 slices twice as far apart as the points, a first cell of 0.25 m, six levels, each twice the last, so the finest answers within 6 m of the eye and the last within 192 m. Past that the air is lit.

**How a froxel reads it.** The slices lie across the world axis the sun's direction has most of. From the froxel's point the line to the sun is followed to the two slices next to it on the sun's side, each read at the place the line meets it through a uniform cubic B-spline of 4 × 4 points, and the two are mixed by the distance. The spline's four weights at `t` past the second point are `(1-t)³/6`, `(4 - 6t² + 3t³)/6`, the same of `1-t`, and `t³/6`. Their sum: expand and the terms in `t`, `t²` and `t³` cancel, leaving 6/6. The answer is one less the blocked weight over the known weight, summed in one order, so a neighbourhood with nothing blocked reads exactly 1 and one wholly blocked exactly 0.

- *Following the sun's line* makes the blur lie across the shaft and not along it: a shaft's edge keeps its direction between the points instead of stepping from slice to slice.
- *Reading only sunward* means a point just above lit flat ground reads air above it, never a point inside the ground, when the slices are level (the sun over some 35° to 45°). On a slope the spline's two cells to the uphill side can still reach into it. It costs a leak: air within two slices under an occluder can read the lit points over it. At the first level that is up to 1 m, at the last 32 m.
- *With a low sun* the slices stand upright and the spline reaches two cells down: air within two cells of the ground reads points under it and darkens, in the open as well. Two cells are 0.5 m at the first level and 16 m at the last. By the spline's own weights, over flat ground at a step of the lattice and averaged over a point's place between two slices, air 1.7 m up loses this share of its direct sun: none on cells up to 1 m; at 15° 0.3 % on cells of 2 m, 4 % on 4 m and 9 % on 8 m; at 5° 2 %, 12 % and 23 %. At the ground itself the most is a half. So a low sun's haze is drawn too dark near far ground. This is a stated limit of the first stage.

**One frame, no history.** With the default `refresh_frames` 1 every point a frame needs is asked in that frame, and the picture is a function of the frame alone. What it draws is neither grain (no random number is in it) nor blocks (the spline has two continuous derivatives): it is the shadow blurred across the sun's line over four cells, 1 m at the first level and 32 m at the last, a weight of 2/3 on the nearest.

**What refreshing over frames adds**: only a cut in rays. With `refresh_frames` k of 2, 4 or 8, a point keeps its answer and is asked again every k frames, in an order that is a function of its index in the world (the eight points of each 2 × 2 × 2 block have the eight orders), and a point a frame needs that has no answer is asked at once. It smooths nothing: over a scene that stands still the picture is k 1's once every point has been asked again. What moves (leaves, a cart, the sun) is up to k - 1 frames late in the air.

## Rays a frame

A point is asked only if some froxel in front of a view's surfaces can read it: its readers lie in a box behind it on the sun's line, and the box is held to the level's reach, the view's sides, and the farthest surface of the picture's tiles (20 × 12) it covers. Counted by that rule over every point (arithmetic; 16:9, 60° tall, looking level, the eye 1.7 m over flat ground; *open* to the sky above the horizon, *closed* with every tile's surface at 30 m):

| Volume | Points held | Sun at 50°, open | 20°, open | 50°, closed | 20°, closed |
|---|---|---|---|---|---|
| 64 a side, 6 levels (the default) | 786,432 | 65,198 | 48,527 | 48,257 | 34,207 |
| 128 a side, 5 levels | 5,242,880 | 328,485 | 265,485 | 196,519 | 158,456 |

Against 921,600 the default asks one in 14 to one in 27. Divide by k for the refresh, for a still eye. A second view shares every point both see.

**Memory.** Two bits a point, blocked and known: 64 × 64 × 32 × 6 × 2 / 8 = **196,608 bytes** for the default, 1,310,720 for 128 a side and five levels, one buffer of `uint2` words of 32 points, for every view. The tiles are 240 floats a view, and the frame's block 1,536 bytes a frame in flight.

**On the screen.** At 3840 × 2160 a unit of tangent is 1,871 pixels under that camera. Over the distances a level past the first answers (from the last one's hand-over to its own reach), a cell of the default volume is 187 down to 78 pixels wide, and of the 128 one 72 down to 33; the first level's cells grow past that nearer the eye than 2.5 m. A froxel's column is 24. The default is coarse beside the froxels, and whether it is too coarse is a question for the pictures.

**What else the frame does**: the tiles read every word of the visibility buffer once (8.3 million at 3840 × 2160), the ray pass visits every point held to decide whether to ask it, and a froxel's fill loads at most 16 words a level where it scatters anything. None of the three is measured.

## Where the rays start and end

A ray leaves its point with no offset, since there is no surface to leave, and has no far end. It goes against the frame's own top-level structure by the resolve's own shadow query. **That structure holds what a point in the picture's air needs**: the picture's clusters, and the casters inside the view's volume swept towards the sun, which inside the bounds the scene was loaded with is every place from which a caster could shade a point in view ([renderer](../subsystems/renderer.md#shadows)). Its limits are the renderer's: a caster past `shadow_distance`, a form the far-field functions draw, and anything `--no-shadow-casters` leaves out cast no shaft, and the air there is lit. **The sweep ends at those bounds**: ground laid round the eye as it moves (a world's tiles and what stands on them) is not in them, so with the eye far from the load towards the sun the sweep is short, a caster outside the view can be missing, and its shaft goes and comes as the view turns. A point just outside the view's side, which the spline reads for a froxel just inside it, can miss its caster and read lit, over two cells of the picture's edge: 0.5 m of air at the first level, 16 m at the last.

The outer seam is a fade: over the last four cells of the last level (160 to 192 m) the shadow goes to none, in haze that by then hides most of it.

**The moon casts none.** The medium takes no moonlight today, so there is no light for a moon's shaft to be cut from. Below 2.9° under the horizon the volume is not made.

## In the world, with no absolute position

A level's index of a point is a whole number of steps from the world's corner, and a step divides the 64 m cell a whole number of times. The CPU finds the window's corner twice: as an index in 64-bit integers, of which the card gets the low 32 bits, and in metres from the eye, from the eye's place in its own cell. A point is stored at its index modulo the volume's size, so an eye that moves leaves every point where it is, in the world and in the buffer.

An example, in single precision, at the first level (0.25 m, 64 a side) along x, the eye at x = 420,000.30 m: cell 6,562, 32.3 m into it. The eye's step is `floor(32.3 / 0.25)` = 129, the window starts at step 97 of the cell, and its corner is `24.25 - 32.3` = -8.05 m from the eye. The point at 30.125 m into the cell is the window's 23rd from 0: `-8.05 + 23.5 × 0.25` = -2.175, which is `30.125 - 32.3`. A quarter metre on, the eye is 32.55 m in, its step 130, the window starts at 98, the corner is -8.05 again, and the same point is the 22nd: `-8.05 + 22.5 × 0.25` = -2.425 = `30.125 - 32.55`. Its index in the world is 6,562 × 256 + 120 = 1,679,992 both times, and so is its bit: 1,679,992 modulo 64 = 56. Held as one float, the eye's position would have been 420,000.3125: at that distance a float steps by 31 mm.

## What could crawl

| Choice that could | What is done |
|---|---|
| Points tied to the view's froxels slide over the shadow's edges in a turn | the points are the world's; a turn moves none |
| A window that follows the eye by less than a cell | it moves by whole cells, and a point keeps its place |
| An order of refreshing tied to the screen or the frame | an order of the point's own index in the world |
| The cross-fade's dither, which the shadow query keys on a pixel | keyed on the point's index inside its 64 m cell of the world, so a world moved by whole cells keeps it too |
| Points just outside the view, whose casters the frame's structures may lack | **not hidden**: within two cells of the picture's edge a shaft can read lit, and that edge turns with the view |
| Casters outside the view, past the bounds the scene was loaded with | **not hidden**: the renderer's sweep ends there ([above](#where-the-rays-start-and-end)) |
| The change of level | a blend over four cells, at a distance from the eye, which a turn does not change |
| The froxels' own reading, between their centres | as under the cascaded maps: the froxels are the medium's, and the volume's blur is wider than a froxel in most of its reach |
| The slicing axis changing as the sun crosses about 40° | once each way in a day, in one frame; not hidden |
| Leaves that sway across a point's ray | the bit toggles; the spline gives one point at most 4/9 of a slice's weight |

## Sources

1. NASA, *Sun Fact Sheet* (nssdc.gsfc.nasa.gov/planetary/factsheet/sunfact.html), opened 2026-12-23: the apparent diameters. The page states no terms.
2. W. K. Smith, A. K. Knapp, W. A. Reiners, "Penumbral Effects on Sunlight Penetration in Plant Communities", *Ecology* 70(6), 1989, 1603–1609, doi 10.2307/1938093. **Not opened**: the abstract's findings as the search tool quoted them.
3. T. Engelhardt, C. Dachsbacher, "Epipolar Sampling for Shadows and Crepuscular Rays in Participating Media with Single Scattering", I3D 2010, 119–125, doi 10.1145/1730804.1730823. **Not opened**: the abstract's idea as the search tool gave it.
4. I. Baran, J. Chen, J. Ragan-Kelley, F. Durand, J. Lehtinen, "A Hierarchical Volumetric Shadow Algorithm for Single Scattering", 2010, the authors' page (groups.csail.mit.edu/graphics/volumeshadows/), opened: the method in outline and its erratum on timings. No terms stated; no code opened.
5. J. Chen, I. Baran, F. Durand, W. Jarosz, "Real-Time Volumetric Shadows using 1D Min-Max Mipmaps", I3D 2011, doi 10.1145/1944745.1944752, the authors' page (wojtek.cs.dartmouth.edu/publications/chen11realtime.html), opened: the method in outline. The authors' and the publisher's copyright, for personal use; a patent on the technique is listed there. Nothing of it is used.
6. A High-Performance Graphics 2023 paper on a shared world-space shadow grid for froxels (diglib7.eg.org, hpg20231136). **Not read**: the server refused the request.
7. F. Losasso, H. Hoppe, "Geometry Clipmaps: Terrain Rendering Using Nested Regular Grids", 2004, the author's page (hhoppe.com/proj/geomclipmap/), opened: the nested grids and their refilling. Wrapped addressing is not on that page and is this tree's own arithmetic here.

The spline's weights are the textbook uniform cubic B-spline's; the sum above is worked out here, since the two pages tried for it did not have it.
