# The sun's shadow by a point of its disc

Roadmap R455, first stage (2026-12-23). **A draft written as text: nothing on this page has been compiled, run, flown or looked at.** The numbers marked *computed* are arithmetic, done outside the engine with the formulas given here; every other number names its source.

The resolve asks one shadow ray a pixel, to the middle of the sun, so a tower's shadow is as sharp a hundred metres away as at its foot. The sun is a disc. A point near a shadow's edge sees part of it, and the band where that happens, the penumbra, widens with the distance to the caster. This stage keeps the one ray and aims it at a point of the disc that changes with the pixel and the frame, for the sun and the moon; the engine's accumulation settles the answers into the band. It is a switch, `renderer.shadow.sun_disc`, off by default.

## The discs' sizes

| | mean | largest | smallest | why it varies |
|---|---|---|---|---|
| Sun | 1919″, 9.304 mrad | 1952″, 9.464 mrad | 1887″, 9.148 mrad | the orbit's eccentricity: ±1.7 % over a year [1] |
| Moon | 1896″, 9.192 mrad | 9.565 mrad at 363,300 km | 8.569 mrad at 405,500 km | its own orbit: 11.6 % from one extreme to the other [2, 3] |

These are full diameters. The arc seconds are the fact sheets'; the moon's extremes are computed from their mean radius (1,737.4 km) and their perigee and apogee.

**The engine already has these numbers, and there is one disc.** The sky draws both from `gfx::SkyParams::sun.w` and `moon.w` (radii, radians), which the sky's provider computes for the day: 4.65 mrad for the sun at one astronomical unit, and the moon's by its distance ([the discs' sizes](../subsystems/renderer.md#the-discs-sizes)). The shadow's sample reads the same two words. A scene that enlarges its discs with `Sky.disc_scale` therefore widens its penumbrae by the same factor. A scene that names no sky has no disc of any size and keeps its hard edge.

## The sun's darkening towards its limb

The sun's disc is brighter in the middle than at its edge, and more so in blue than in red, as the sky's own law already has it. Neckel and Labs measured it from 303 to 1,099 nm [4]. The range is in the paper's title; its abstract page was read, and no coefficient was read from either. The sky uses the simplest form, one linear coefficient a channel, `I(μ) = 1 − u (1 − μ)`, μ the cosine of the angle at the sun's surface, with u = 0.48, 0.60, 0.72 (`k_sky_limb`, commented as 680, 550 and 450 nm). **Those three values have no source**: they stood in the tree before this row and name none, they are what the sky draws, and the sample takes them from the same constant so that the two agree. If they are ever corrected, both move together. One paper on such coefficients was opened, Heyrovský's: the paper's own text, from the copy the fetch tool saved [9]. No value on this page is taken from it, and nothing here rests on it.

The sample needs one density for three channels, and takes the luminance-weighted law. With each channel's law divided by its own mean over the disc (1 − u/3) and weighted 0.2126, 0.7152, 0.0722, the disc's luminance over its mean is A + Bμ with **A = 0.515810 and B = 0.726286** (computed). What that leaves out is a colour across the penumbra: the red and the blue share of the light past an edge differ by at most 0.99 % (computed). What the darkening changes at all, against an evenly bright disc, is at most 2.0 % of the light at any place in the band; the middle 80 % of the light changes over 0.6475 of the full width, where an even disc has 0.6875 (computed).

**The moon's darkening is not carried.** What the moon has is a phase. A shadow under a half moon is the shadow of half a disc, so the sample is spread over the **lit part**, the disc on the sun's side of the terminator. It is spread evenly there, which is this stage's choice, the simplest density that has the phase, and rests on no source. (A search result's excerpt of a 1963 report says that the full moon's disc is nearly uniform out to its edge [5, the excerpt alone]; nothing is pinned by it.) The sky shades the moon as a matte ball, dimmer towards its edge and the terminator, and the sample does not follow it. At full moon the two disagree by the ball's darkening, in a band 9 cm wide 10 m from its caster; the difference has not been put to a picture.

## The penumbra's width

An edge h away along the ray blurs over h times the disc's diameter in radians. Along the ground, in the light's own direction, the band is longer by one over the sine of its elevation. All computed, at 9.30 mrad:

| caster's edge to the receiver | across the ray | on level ground, light 30° up |
|---|---:|---:|
| a pole's side, 1 m | 0.9 cm | 1.9 cm |
| a pole's top or a tower's edge, 10 m | 9.3 cm | 18.6 cm |
| a leaf, 20 m | 18.6 cm | 37 cm |
| a tower's edge, 100 m | 0.93 m | 1.86 m |
| a tower's edge, 300 m | 2.79 m | 5.6 m |

The distance is along the ray, not the caster's height: a tower's top 50 m up with the sun 30° high is 100 m away. A pole 10 cm thick has no full shadow left past about 10.8 m, where the disc is as wide as the pole.

At 2,160 rows and 55° a pixel is about 0.44 mrad, so a penumbra is a pixel wide at about 21 times the caster's distance: a leaf 20 m up is softened visibly to some 420 m.

## Under a canopy

A small gap between leaves throws an image of the sun rather than of the gap. That is why the light under trees falls in round, overlapping spots [6]: at a distance h the image is h × 9.3 mrad across, 9 cm from 10 m and 19 cm from 20 m, whatever the gap's shape, as long as the gap is much smaller than that. A gap much larger throws its own shape with a soft border. The two meet where the gap is as wide as the image, 0.0093 of its distance (the disc's diameter in radians): a round gap narrower than that lets no point of the ground see the whole disc.

For a forest floor this predicts few hard leaf outlines, many dim round spots, brighter where they overlap, and full sun only where a hole is wide.

**One ray a pixel to a point of the disc gives this by itself**, with nothing said about leaves: the share of the points that pass a gap, at each place on the ground, is the image. Three limits come with it:

- **Dim images are grainy.** The accumulation's cycle has 16 phases, so one pixel's cycle resolves the light in sixteenths, and a pixel's sixteen points are the same every cycle. A gap that passes a hundredth of the disc is seen by about one pixel in six, in one frame of its sixteen, and never by the rest: a faint speckle and not a faint spot. The neighbouring pixels' points differ, so the mean over an area is right.
- **The gaps have to be in the leaves' geometry or masks.** Beyond R139's distance a masked leaf is solid to the sun's ray ([below](#the-two-reconciliations)), and there are no gaps inside it to throw an image.
- Leaves that move faster than the history follows are the accumulation's old problem; this adds noise to it. Moving leaves are on the list of pictures.

## The sample

`domain/gfx/shaders/sun_disc.slang` holds it once, with no binding; `domain/gfx/tests/sun_disc_reference.h` mirrors it in double precision.

**Drawn as the light is spread, so the plain mean is the answer.** The light a surface receives is the integral over the disc of radiance times visibility. A point drawn with a density proportional to the radiance makes the estimate the visibility alone, with no weight; its expectation is the radiance-weighted visibility, which is what unbiased means here. The other choice, points evenly over the area with the darkening as a weight, has the same mean, but a fully lit pixel would then change with the weight from frame to frame, between 0.52 and 1.24 of its light (computed: A, and A + B), and the resolve would have to carry a factor beside a yes or no. It is refused for that.

- **The radius.** The share of the light from where the cosine is under μ is `A μ² + (2B/3) μ³`. The sample inverts it with a start that is never under the root and two of Newton's steps, whose residual is under 4 × 10⁻⁸ over the range (computed). The angle is a full turn times the second coordinate.
- **The moon.** A point of the whole disc whose chord is pressed towards the lit side: at height y the lit part runs from c√(1 − y²) to √(1 − y²), c being the cosine between the moon and the sun. Each chord is scaled by the same factor, so an even density stays even. The lit part's middle stands 4(1 + c)/(3π) of a radius towards the sun.
- **The direction** is the inverse of the sky's own test for its disc, whose distance is a ratio of sines: a point at one radius is on the limb the sky draws.

**The sequence is the accumulation's own.** The accumulation offsets frame k by the k-th of 16 Halton (2, 3) points ([the sampling page](temporal-sampling.md)). The frame's two disc coordinates are those same two numbers plus a half; no second sequence is kept. Every pixel turns them by a constant of its own, modulo one (a rotation in the manner of Cranley and Patterson [7], by interleaved gradient noise [8], both cited as known and not read; the noise's constants are the ones `display.slang` already dithers by), so neighbours ask about different points in one frame and each pixel's own sixteen are the sequence shifted. The turn is computed in 32-bit integers, and the frame's word is packed on the CPU, so a pixel and a phase give the same coordinates on every machine and a replay is the same bytes.

One coupling follows. The same two numbers move the pixel's sample position and the disc's point, so inside one pixel the two are correlated over the cycle. The pixel's own turn separates neighbours, but one pixel's mean is of 16 pairs and not of 16 × 16. Its effect is within the settled errors below.

**What a cycle gives**, over a 24 × 24 tile (computed, and the bounds the no-device cases hold): the mean point within 6 × 10⁻⁴ of a radius of the middle; the second moments 0.2260 and 0.2259 where the disc's is 0.22579; the share of the light past any of 19 lines across the disc within 0.4 % of the closed form. One pixel's own sixteen: the mean within 0.127 of a radius at the worst, 0.088 rms.

**How near the truth a settled pixel is.** The accumulation's running mean gives each new frame a tenth. For a straight edge, the rms error of a pixel in the band is 0.065 to 0.073 of the light (computed, for bands 1 to 16 pixels wide), against 0.050 for the edge's own anti-aliasing with no disc at all. So a settled penumbra carries a grain a third to a half stronger than what the accumulation already leaves on an edge, spread over the band.

## Where the ray is aimed

Only the ray's direction changes. The point it leaves from, the side of a leaf it leaves on, the shading, the transmitted light and the cascaded maps all take the light's own direction, as before.

| reader | this stage |
|---|---|
| the resolve's sun ray: opaque, foliage, specular, the water's surface, bed and eye rays, and the sun at what a refracted ray meets under water (`shadow_visibility`) | aimed, `disc_aimed` |
| the half-rate sun pass and the whole-rate one (`resolve_half_sun.slang`), its alternating form (`sun_alternate.slang`, R162) included | aimed, the same point for the same pixel |
| the moon, as the array's directional light under a sky | aimed, its lit part |
| the reference path tracer | **did not sample the disc; does now** with `ReferenceSettings::sun_disc`, from its own random stream; on wet ground the water's sheet and foam (`path_trace_wet.slang`) take the ground's own point |
| the bounce: the sun at its hits, and its ray to the open sky (`gi_update.slang`) | left at the middle |
| what a mirror, a glass or the water's reflection shows (`hit_shade.slang`) | left at the middle |
| the far field's sun ray | left at the middle |
| lamps and fires | not this row's: their size is their own |
| the grass's contact march | left at the middle |
| the lit air | asks the cascaded maps, no ray |

What the ones left sharp look like where they meet:

- **A mirror or still water** shows a hard shadow edge where the ground beside it has a soft one. This is the one a viewer can see, on a puddle at a tower's foot. The reflection's rays have no history of their own, so aiming them would put raw grain into the mirror; it is a later stage's.
- **The bounce** remembers its own frames. The rule of [the sampling page](temporal-sampling.md) is one history per signal, so its rays are not made noisy for a second one.
- **The far field**'s shadows stay hard, a mountain's at sunset among them, whose band from 5 km is 46 m wide.

**At the picture's border.** What stands outside the view and may shadow it is found by sweeping the view along the light's middle direction. A ray to the disc's edge leaves that sweep by up to its length times the disc's radius, 0.47 m at 100 m (computed), so a caster just past the sweep's side can be missing for part of the disc, and a penumbra at the border is then too light. Not mended in this stage: a wider sweep keeps more casters every frame.

## A frame with no history

**The rule: a frame with no frame before it draws today's hard edge, to the disc's middle.** The first frame, a cut, a resize, a debug view and the shaded frame after one, and any run with the accumulation off are such frames. So no **whole frame** without a history is bare grain, but for two the rule cannot see: a host that moves the camera far in one frame without `history_reset`, and a fast roll or change of the field of view, which move the picture and not the direction the camera looks. **A single pixel can be**: one uncovered while the view is steady (below, "What this leaves open").

The choice is made **per frame, not per pixel**. The accumulation finds that a pixel has no history after the resolve has drawn it, so the resolve cannot ask. What the frame does know is how many frames have followed the last one with no history, and how fast the view turns. From those the CPU makes one word:

1. **No frame before this one: 0**, and every ray goes to the middle.
2. **The frames after it open the disc.** Every pixel has its own whole turn of the sequence from the first of them, and its point is drawn in towards the middle by a share of the radius, a sixteenth more each frame, the whole after one cycle. The grain lies only in the part already open.
3. **A turning view closes it**, by the same share: whole up to 8 pixels a frame, half at 16, none at 24 (12, 24 and 37° a second at 60 frames a second, 55° and 2,160 rows). The two ends are chosen, with no source; the pictures decide them. A turn does not start the opening again. The share is this frame's turn's alone, so **a turn that starts or stops between two frames changes it at once**: from rest to 24 pixels or more, a flick of a mouse, a soft edge is hard in one frame, in the same place; at a dead stop the disc is whole again in one frame, and the picture softens at the blend's tenth a frame. Whether that wants a limit is for the pictures.

**Why the radius and not the turn.** Two rules were drafted and refused, one point for every pixel in a fast turn, and a pixels' turn that grows after a reset. In both, the pixels of a frame ask about nearly one point, so the frame holds one edge, displaced within its band; and the clip described below, where neighbours agree, replaces a moving pixel's history by that edge. The whole edge then steps about its band. A pattern drawn in by a share stands round the middle in every frame, so the edge gets wider or narrower and stays where it is. (The sun's does. Under a moon that is not full it also slides between the disc's middle and the lit part's, 0.42 of a radius away at a half moon and up to 0.85 towards a new one: evenly as the disc opens after a cut, and the whole way at once where a sudden turn takes the share.) *Computed*, for one straight edge over a band 50 pixels wide, whole-pixel motion, a history always found, the accumulation's weight and clip: the furthest the edge's mean place moves between two frames, in radii of the disc; and its softness, the sum over the band of c (1 − c) in radii, c the column's mean light, 0.27 when settled and still.

| view | turn grown after a reset, hard past 16 px | whole turn at once, hard past 16 px | **the radius by a share** |
|---|---:|---:|---:|
| a cut onto a pan of 4 px: the edge moves | 0.70 | 0.004 | 0.002 |
| a fast turn that drops to 8 px | 1.03 | 0.002 | 0.002 |
| a turn at 15 and 17 px by turns | 0.78 | 0.001 | 0.003 |
| the same turn: softness | 0.01 to 0.04 | 0.01 to 0.05 | 0.11 |
| a turn slowing from 30 px to 0: the largest step of the softness in a frame | 0.07 | 0.04 | 0.013 |

**What it costs is time after a cut**, in a still view (computed: the grain, which is the spread between pixels, and the rms error from the truth, both as shares of the light, evenly over the band):

| frame after the reset | whole disc at once: grain | error | **opened over a cycle**: grain | error | softness of it |
|---:|---:|---:|---:|---:|---:|
| 1 | 0 | 0.249 | 0 | 0.249 | 0.00 |
| 2 | 0.184 | 0.222 | 0.046 | 0.245 | 0.01 |
| 4 | 0.117 | 0.132 | 0.045 | 0.227 | 0.03 |
| 8 | 0.075 | 0.081 | 0.041 | 0.191 | 0.07 |
| 16 | 0.058 | 0.060 | 0.049 | 0.120 | 0.16 |
| 32 | 0.064 | 0.064 | 0.059 | 0.063 | 0.26 |
| 64 | 0.065 | 0.065 | 0.065 | 0.065 | 0.27 |

**What a viewer should see** (from the arithmetic; no picture has been taken):

- *After a cut*: a hard edge, which widens evenly and is soft in about half a second at 60 frames a second.
- *Standing still, or in a pan of up to 8 pixels a frame*: a soft edge with a fine grain, somewhat narrower while the view moves (softness 0.22).
- *In a faster turn*: the edges draw in as the turn quickens, hard past 24 pixels a frame, and open again as it slows; in one frame where the turn starts in one.
- *Held at about 16 pixels a frame*: penumbrae at some two fifths of their settled softness, steady, with no pulse.

**What this leaves open.** With the view steady or turning slowly, a pixel uncovered this frame (behind a trunk one walks past, at the picture's border in a slow pan, behind a moving leaf) has no history and the disc is open. If it lies in a penumbra it shows **one raw sample, black or white, and that sample then fades slowly**. The accumulation's weight is the frame's and not the pixel's, so the raw sample becomes the pixel's history and each later frame takes a tenth of what is left away: 35 % of it stands after 10 frames, 12 % after 20, and it takes 22 to fall under a tenth, over a third of a second (computed, for a pixel that stays still; where the view moves the clip below shortens it, by how much was not computed). The turn's rule does not catch it, since it asks how the view turns and not how it moves: walking at 1.4 m/s past a trunk 3 m away uncovers some 18 pixels a frame of a far background at 2,160 rows, 12 of ground 10 m away (computed), a strip of grain that follows the trunk wherever the ground behind it is in a penumbra. Only pixels both uncovered and in a penumbra do this. A test per pixel needs the resolve to know last frame's answer, which R162's alternating sun brings; it is the next stage, and a default waits for it unless the pictures show it is not seen.

**While the view moves.** A pixel whose surface moved more than a quarter of a pixel has its history clipped to its 3 × 3 neighbours' mean, give or take 1.25 standard deviations (`renderer.reconstruction.clip_moving`). Where all nine samples agree, the clip leaves nothing of the history but their answer. Near a band's ends they often do: where nine tenths of the light arrives, all nine agree in 39 frames of a hundred (0.9⁹ + 0.1⁹, computed for independent samples). So in motion the band's ends are expected to snap to lit or dark and flicker, and the band to look narrower than it is. The settled errors above are a still view's. None of this has been measured.

**On water** the accumulation always clips and gives the new frame at least a quarter, so a penumbra on its surface or its bed settles over fewer frames and keeps more grain, even in a still view.

**The mean mode** weighs a cycle's frames alike and takes the whole disc from its first frame: its picture is right at the cycle's end, which is where a capture reads it, and grain before that.

**What refuses the sample.** The switch draws the hard edge and logs once why with the accumulation off, with a provider of another reconstruction in its place, with a cycle under four phases, or with either of the accumulation's two light witnesses on. The witnesses take a pixel whose light changed for one whose history is stale; here the light of a penumbra changes every frame. Outside the mean mode it also refuses a view resampled from a wider source (Panini), which the accumulation gives no history, and a `renderer.reconstruction.weight` over 0.25, at which the settled picture keeps more than a seventh of one frame's variance. A debug view is not accumulated and draws the hard edge with no message.

## The two reconciliations

**R139, the masks beyond a distance.** Past 193 m (at 2,160 rows) the sun's ray takes a masked leaf as solid, because a caster 10 m above its receiver blurs over 9.3 cm there, about a pixel, so the holes inside a leaf cannot show ([the rule](../subsystems/renderer.md#the-suns-masks-by-region-and-by-distance)). The rule already counts in penumbrae; the picture did not draw them. Now it does, and nothing in the rule changes: the distance is the receiver's, which aiming does not move. Two notes. The solid leaf's outline is now blurred too, as the argument assumed. And the rule's 9.30 mrad is a constant (`gfx::k_sun_angular_diameter`): a scene with a `disc_scale` over 1 has wider penumbrae than the rule counts, so its rule is stricter than it need be, never looser.

**R126, the half rate.** In a surround's side columns one ray answers a 2 × 2 block, for its top-left pixel. The block's ray takes that pixel's own turn and the frame's own phase, so it walks the same sixteen points of the disc as a whole-rate pixel, one a frame. The rate is in space and not in time, so there are no two periods to beat. The three other pixels take the block's answer: the grain there is two pixels wide.

**R162, half the rays in alternate frames** (built 2026-12-24, off, not yet drawn on a card), gives each half of the pixels every other frame, and orders the accumulation's offsets in pairs so that each half sees a well-spread run of eight. The disc's coordinates are read from the offset the frame was given, so they follow that order without a change here: each pixel settles over eight points and not sixteen. A pixel out of its turn takes the answer of the frame before, which was asked of that frame's point, so every point counts twice and one frame late. Whether eight are enough is for the pictures, and none has been drawn with both switches on.

## What is untouched

- **The offset and the ties.** The ray leaves from the same point, offset along the surface's normal by the same length; no visibility id depends on it.
- **The cascaded maps** (`--shadows csm`): no ray, so nothing to aim. The switch adds no constant to a pipeline whose shadows are maps.
- **A device with no ray queries** draws the maps, as it did.
- **The switch off**: no pipeline carries the constant, the shader's branch folds away, the block's word is 0.

## How it is judged

`sun disc: …` cases need no device: the points lie on the disc, a cycle's mean, moments and edge shares are the disc's, a pixel and a frame give a pinned point, one frame's points stand round the middle at every share of the radius (which is what keeps an edge in its place), the moon's points are on its lit part, and the frame's word follows the rules above. No case draws an edge through the accumulation while the view turns.

`sun disc scene: …` cases need a card and **have not run**. A wall under a sky whose discs are drawn at the largest `disc_scale`, 20, has a penumbra some 30 pixels wide at 256 × 144. The settled picture's profile across it is held to the reference path tracer's within 0.05 of the light, for the sun and the moon, and both are held to the closed form of a straight edge across the darkened disc for the sun. The first frame after a reset, a run with the accumulation off, a debug view and the frame after it are held to the switch's off side byte for byte, and a replay to itself. The shader is held to its double-precision mirror only through that profile, which is always the whole disc's: the shader's own share of the radius is not in it, and is held by one bound, that the second frame after a reset differs from the hard edge in under a sixteenth of the bytes the last one does. There is no case that reads the shader's points back one by one. The reference path tracer draws its points through the same functions of `sun_disc.slang` as the resolve, from its own random numbers, so an error in those functions would be in both: the sun's closed form is the judge apart from them, and the moon has none on a card.

Pictures, none taken: a tower's shadow at 10, 100 and 300 m beside the reference; a forest floor at noon; the frames 1, 2, 4, 16 and 32 after a cut; eight consecutive frames of a turn slowing from 30 pixels a frame, of a cut onto a slow pan and of a turn held at 15 to 17; a turn that starts at 40 pixels a frame from rest, and stops dead; a slow pan along a tree line; a walk past a trunk with a penumbra behind it; leaves moving in a wind; a puddle beside a soft edge; a night with a half moon.

## What a default needs

1. **The cost, which is the rays' own.** Native 3840 × 2160, traced primaries and shadows, the bounce on, **reconstruction and accumulation off**, and `renderer.shadow.sun_disc=forced`, which changes the ray every pixel and frame with nothing to settle it. Paired with the same flight at `off`. What to expect is a cost in the traversal and not in the arithmetic: neighbouring rays no longer run parallel. The forest path and a town at a low sun are the two worlds.
2. **The pictures above**, at `on` with the accumulation on, beside `off`.
3. **The owner's word**, on the pictures beside the cost.

`forced` is raw grain by design and for that figure alone.

## Sources

Read through the web on 2026-12-23. *Opened* is the page's text as a fetch returned it; any other way a source was read, and one that was not, says so.

1. NASA Space Science Data Coordinated Archive, *Sun Fact Sheet* (updated 2024-05-09), <https://nssdc.gsfc.nasa.gov/planetary/factsheet/sunfact.html>. Opened; the apparent diameters. The page states no terms of use; it is a work of a US government agency.
2. The same archive's *Moon Fact Sheet* (updated 2024-01-11), <https://nssdc.gsfc.nasa.gov/planetary/factsheet/moonfact.html>. Opened; the mean apparent diameter, the mean radius, the perigee and apogee. As above.
3. NASA, *Supermoons*, <https://science.nasa.gov/moon/supermoons/>. Opened: a full moon at its nearest is up to 14 % wider than at its farthest, a check on the computed 11.6 % and no number of ours. The page states no terms; it links to the agency's usage guidelines.
4. H. Neckel and D. Labs, "Solar limb darkening 1986–1990 (λλ303 to 1099 nm)", *Solar Physics* 153, 91–114 (1994), doi:10.1007/BF00712494. The abstract page only. No terms were found on what was read; the paper itself asks for a login and was not read.
5. A search result's excerpt of C. A. Pearse, *Photometry and polarimetry of the moon*, NASA-CR-70713 (1963). The excerpt alone: the report was not opened, and its record, <https://ntrs.nasa.gov/citations/19660010359>, was, which has no abstract and marks it as a work of the US government with public use permitted. No constant, default or test bound rests on it.
6. *Atmospheric Optics*, <https://www.atoptics.co.uk/fz778.htm>. Opened: images of the sun under trees. All rights reserved; nothing is copied from it and no number here is its.
7. R. Cranley and T. N. L. Patterson, "Randomization of number theoretic methods for multiple integration", *SIAM Journal on Numerical Analysis* 13(6) (1976). Not read.
8. J. Jimenez, interleaved gradient noise, from a 2014 course on real-time rendering. Not read; the formula is the one the tree already dithers by.
9. D. Heyrovský, "Computing Limb Darkening Coefficients from Stellar Atmosphere Models", *The Astrophysical Journal* 656, 483–492 (2007), arXiv:astro-ph/0610718. The paper's own text, from the copy the fetch tool saved; the record's licence is arXiv's assumed one for 1991 to 2003, a right for arXiv to distribute. Nothing here rests on it.
