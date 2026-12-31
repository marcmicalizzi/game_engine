# A leak measure for the guided bounce, sharp to a pixel (R578)

A design page, 2026-12-28. Of what is on it only the first stage is built (section 7), and nothing is flown. The tree is cited at `8799892c1` unless another commit is named. A statement with a source is marked [1] to [12] (Sources, at the end); **a statement marked (own) is this page's own reasoning**, and so is all arithmetic. The tree's figures are from the flight of 2026-12-28.

In one paragraph: the leak case compares two pictures that no longer share their rays once the guide is on, so a pixel's difference is a re-draw's noise. More re-draws (way A) measure that noise but do not remove it, and cost about a thousand frames for a bound estimated at 9 to 52 times today's allowance. Holding the guide fixed (way B) restores the pair, but needs three seams in the engine and tests a mode other than the one written. A third way (C) needs no pair: **give the lamp a colour the sky and the sun cannot mix**, and read the lamp's light out of the one picture. It needs no seam in the engine and no extra renderer frame, only work in the test. By estimate it sees a leak of 1.1 to 1.4 % of a pixel's light (9 to 11 of today's allowances) at a false red of at most 1 in 1,000 a view, which misses this page's own target of 1 % narrowly. It is recommended here and not chosen; the rounding floor under that estimate has not been measured.

"The mode as written" below is the guided mode with its three switches (the measured read, the memory, the guide) set as the case sets them. All three are off by default (`settings.cpp` 734, 752, 765), so it is not what a player sees today.

## 1. The problem

`systems/renderer/tests/gi_leak_tests.cpp` lights a lamp in room A and holds that room B beside it and room C above it gain nothing. It draws each view with the lamp down and lit, 64 frames each at 256 x 192, averages the three channels of the linear picture, and holds every dark pixel's difference under an allowance: what the reference path tracer finds there, plus the half float's rounding of both pictures. Where the reference finds nothing that is about 1/819 of the pixel's own light.

That bound is right when both pictures drew the same rays. In every mode but the guided one they do: a ray is a function of the pixel, the cache's clock and a constant (`gi_update.slang:487`). In the guided mode a ray also depends on what the guide has learned, and the guide learns the lamp.

| 2026-12-28, guided mode, the 6 m view | Room beside | Room above |
|---|---|---|
| Pixels held | 2,351 | 7,541 |
| Mean light of a pixel | about 0.058 | about 0.029 |
| Worst pixel, times its allowance | 13.6388 | 45.6457 |
| Its difference | +0.00096639 (1.7 %) | +0.00163778 (5.6 %) |
| The room's mean difference (allowed) | 2.4e-06 (1.02e-04) | -5.1e-07 (7.30e-05) |
| Likeness of the lamp's first and second step | -0.34 | -0.54 |

Two draws of one lamp differ in 0 pixels, so the card repeats itself. Three independent re-draws would give a likeness of -0.5, and light gives near +1. At the red pixel above the light is 0.028656 down, 0.0302938 lit and 0.0286611 at twice the lamp: the second step took the first back. It is noise.

The measure used since (`2dc28c342`) sums signed differences over 16 x 16 blocks, by both steps of the lamp. It widens no number, but in a whole block whose pixels are alike one pixel may reach 256 times its allowance before the block is red, further where it is darker than its block, and a thin line is diluted the same way.

### What "sharp to a pixel" has to mean

Two numbers, stated before the flight, over the 9,892 dark pixels of the view:

- **A clean building is red with a chance of at most 1 in 1,000**, over all the pixels of that one view together (three views held so would make about 3 in 1,000). The card repeats to the bit, so this is not a chance per run (own). It is the chance that a *change* to the code, the driver or the scene, which re-draws the noise, turns a clean case red.
- **A leak of size s in one pixel is red with a chance of at least 9 in 10**, and the case prints s. The target proposed is s no more than 1 % of the pixel's own light, about 8 of today's allowances. That is under both red pixels of the flight (1.7 % and 5.6 %) and about 30 times below the block's reach for one pixel (256 allowances, 31 %, where the block's pixels are alike; further for a pixel darker than its block, about 520 allowances, 65 %, for one like the red pixel above in a block at that room's mean). By today's estimate the way recommended below misses it narrowly.

## 2. What is known

**The variance of a difference.** It is the two variances less twice their covariance, so shared random numbers help exactly as far as the two outputs move together, and nothing guarantees that they do [1][2]. Glasserman and Yao give the conditions: the outputs should respond to the inputs in the same direction and without jumps. With independent draws the variance of the difference does not shrink however small the change studied; with shared numbers and a continuous response it goes to zero with the change. Their advice is to check each place where a small change could alter the order of events [1].

**What breaks the pairing.** Owen warns that once a simulation's own path decides how its random numbers are used, the two runs lose step, and that keeping them in step takes deliberate design [2]. A physics paper on branching random walks meets this case's problem closely: decisions that depend on the walkers' weights part two nearly equal systems, and the correlation then decays quickly. It offers three forms of one remedy, all of which make every run follow common decisions: decisions formed from all the runs together as they go, decisions **stored from one reference run**, and a mixture. Even so the correlation degrades in time; the first form resets the runs at intervals, and the second is repeated with other seeds [3].

*Read against the tree (own):* the guide picks a bin by inverting a stepwise distribution over 128 bins (`gi_guide.slang`, `gi_guide_draw`). Inversion keeps order. But when a learned share moves a boundary across the drawn number, the ray jumps to another bin. That is the discontinuity [1] warns of, and what the ray brings back is learned in turn, which is the decay [3] describes.

**Differences in rendering.** Work on re-rendering after a scene edit uses path tracing with the same random sequence in both frames as its baseline for a difference image, and reports different seeds as much noisier. It then does better by treating the difference as an integral of its own and sampling only the paths the edit touches [4]. An earlier paper likewise updates a picture by an estimated difference image; only its abstract was read [5].

**Testing a renderer against noise.** Subr and Arvo set out one-sample and two-sample tests of mean and variance for rendering estimators, feed them averages of samples so that the values are near normal, and show them catching estimators broken on purpose [6]. Jung, Hanika and Dachsbacher apply Welch's t-test between a renderer and a trusted reference. Three of their findings bind here [7]:

- Tested per pixel on single samples, the test errs both ways. They sum 32 x 32 tiles to get near-normal values.
- A scene with caustics, whose tiles are far from normal, breaks the test's approximation. They advise testing the reference against itself first.
- Inputs that are correlated give misleading results, and a pass proves nothing equal.

**Many pixels at once.** For any set of events, dependent or not, testing each of g at a/g holds the chance of any false alarm to a (Bonferroni) [8]. Nichols and Holmes give the version with no normal assumption, from brain imaging: relabel whole images between the two conditions, record the largest statistic anywhere in the image for each relabelling, and take the threshold from those maxima. This controls the false alarm over the image and localises. A variant scores the size of clusters above a first threshold, and is usually stronger for an effect that is spread out [9]. A cluster that passes does not say which of its pixels is at fault, and relabelling needs the pictures to be exchangeable when nothing leaks. Where there are few pictures they also divide by a spread smoothed over neighbouring places, take its threshold from the relabelling because no formula for it is known, and report more found that way [9].

**Bias of a guided estimator.** When each round's distribution is fixed by earlier rounds alone, each round's estimate stays unbiased, and rounds are uncorrelated though dependent. Weighting rounds by variances estimated from the same samples is unsafe [10]. Subr and Arvo make the related point that using the same samples both to steer and to estimate biases a result [6]. For the cache (own): the guide's weights are the one-sample form of multiple importance sampling, so the *expected* difference between two clean pictures should be zero whatever each guide learned. The tree has one open observation against that: guided walls 0.26 to 0.59 % under the unguided ones under the sky ([`renderer.md`, "Indirect light"](../subsystems/renderer.md#indirect-light-the-world-space-cache)), not explained. A level shift common to both pictures cancels in A and B, and C does not see it, since it keeps the sky's colour.

**Tagging the source.** Radiation transport has the same question, how much of this reading came from *there*, and answers it without a second run: a particle carries a tag of where it was made, and the score is split into bins by the tag [11]. This is where way C comes from.

**A published leak test.** None was found that puts a number on leaking the way this case does. The nearest is a paper on probe lighting that puts a camera in the back corner of a closed room lit by one doorway, and compares with a path-traced picture by an error image and by eye [12]. It gives no threshold and no false-alarm rate.

## 3. What the engine lets a test hold today

| Wanted | In the tree | Where |
|---|---|---|
| A seed for the cache's rays | **Missing.** The ray's seed is pixel, clock, constant | `gi_update.slang:487` |
| Setting the cache's clock | **Missing.** `gi_frame_` is private and starts at 0. `renderer.gi.preroll` (0 to 64) moves it, but the runs then share their earlier steps, and the pre-roll changes how settled the cache is | `scene_renderer.cpp` 5045-5086; `settings.cpp:1020` |
| Emptying the cells and keeping the guides | **Missing.** A reset happens only when the cache is made or destroyed; an eye jump adds pre-roll and clears nothing | `scene_renderer.cpp` 1394, 2412 |
| Stopping the guide's learning | **Missing.** The fold always runs with the guide on | `gi_guide.slang` 138-180 |
| Reading a guide out, or handing it to another renderer | **Missing.** The buffer is private | `scene_renderer.h` |
| A lamp's colour | **There**, a linear RGB value | `fire.h:70` |
| Three linear channels a pixel | **There.** The case averages them today | `capture.h:90` |
| The sky's colour, for a scene that names none | A constant, (0.55, 0.70, 0.90) | `lighting.h:120` |

## 4. The ways

### A. A noise floor from re-draws at more than one seed

**Draws.** m pictures with the lamp down and m with it lit, each at its own seed, 64 frames each. A pixel's statistic is the difference of the two means over its measured spread.

**Seam.** One: a setting that offsets the cache's clock or salts the ray's seed. Without it, pre-rolls of 0, 32 and 64 give at most about three draws, neither fully independent nor equally settled (own). One renderer captured again after more frames is a further draw with no seam, since its clock runs on. But those draws stay correlated until the memory has turned over, up to 256 frames each, and the guide goes on learning between them, so it is not a full answer either.

**Statistics.** Let d be the standard deviation of one pixel over re-draws. For 1 in 1,000 over 9,892 pixels, each pixel is tested at 1.0e-07, one-sided, which is 5.2 standard deviations if d is known. With d estimated at each pixel from its own m + m draws, the quantile is Student's at 2m - 2 degrees of freedom:

| m | Frames (2m x 64) | Quantile, own spread | Gain at the threshold | Gain at the threshold if d were known |
|---|---|---|---|---|
| 2 | 256 | 2,224 | 2,224 d | 5.2 d |
| 3 | 384 | 74 | 60 d | 4.2 d |
| 4 | 512 | 26 | 19 d | 3.7 d |
| 6 | 768 | 12.5 | 7.2 d | 3.0 d |
| 8 | 1,024 | 9.4 | 4.7 d | 2.6 d |
| 16 | 2,048 | 6.7 | 2.4 d | 1.8 d |

For a red 9 times in 10 the leak has to stand above that threshold by the test's own scatter: at m = 8, about 5.9 d with the own spread (the spread's own error counts too; at 5.3 d it is found only about 3 times in 4) and 3.2 d with d known.

- **Two seeds do not give a per-pixel test.** Two draws a side leave two degrees of freedom. The spread has to be pooled over the room, which assumes each pixel's noise is the same fraction of its light and near normal. The flight cannot say whether the noise is normal: one worst pixel a room and a small mean fit a normal law and a heavy tail alike. [7] warns of the second, so it has to be measured before it is assumed away.
- **Relabelling** [9] needs no normal law, but needs at least 1,000 relabellings for 1 in 1,000: 924 at m = 6, 3,432 at m = 7. So m = 7, 14 pictures, 896 frames.
- **A spread smoothed over neighbouring pixels** [9], with the threshold from relabelling, sits between each pixel's own spread and the room's. It would bring m = 7 nearer the "d known" column; how near is not known here. It assumes neighbours have like spreads, which holds along a wall and not across its edge (own). If A is ever built, this is the form to build. It does not change A's place below, because "d known" is already its best case there.
- **How large is d?** Not measured. If the flight's worst pixels are ordinary maxima of normal noise over their rooms (3.3 and 3.7 standard deviations), the *difference* has a standard deviation of about 4 allowances beside and 12 above, and d is about 2.9 and 8.8 allowances (0.35 % and 1.1 % of the pixel). This is an assumed figure and may err either way: the two pictures were still partly paired, which makes it low, and a heavy tail would make it high.
- So, by that assumed d, at m = 8 one pixel is seen from about 9 to 17 allowances beside and 28 to 52 above. To see one allowance would take about 700 pictures a side beside and 6,600 above.

**A thin line.** A sum along windows of 16 pixels in four directions makes about 40,000 tests (5.45 standard deviations) and gains 4 if the pixels' noise is independent, about 2.8 if neighbours share a cell in pairs. At m = 8, d known, that is about 0.8 to 1.2 d a pixel. It is an estimate for near-independent pixels; noise shared over wider patches gains less.

**Cannot see:** anything under those sizes; a leak whose own strength changes with the seed as much as the noise does. **Good for:** the mode as written, unchanged, and any light, coloured or not. It is the only way of the three that also measures d, which the engine might want for other reasons.

### B. The guide held fixed between the two pictures

**Draws.** 64 frames to teach a guide, then lamp down and lamp lit, 64 frames each, both reading that one guide and drawing the same numbers: 192 frames. This is the stored form of the remedy in [3].

**Seams.** Three, all missing. (1) A flag that skips the guide's fold and its adds. (2) A reset of the cells and the clock that keeps the guides (today's clears both, `gi_update.slang:844-853`), or passing the guide table from one renderer to the other. (3) Freezing in each renderer separately is not enough, since each would freeze a guide taught by its own lamp, so the test must also be able to change the lamp's intensity in a running renderer, or pass the guide table from one renderer to the other. The renderer takes the scene's lamps when it is made (`scene_renderer.cpp:942`), and no setter was found.

**Statistics.** With the rays paired again, the noise cancels and the bound is arithmetic, not chance: today's allowance, one pixel, one allowance (0.12 %). A thin line is then seen as each of its pixels is. One thing stands in the way: this mode also has the cache's memory on, which rounds each cell's mean up or down by a hash of the cell's own sums (`gi_update.slang:999-1005`), and one unit's change re-draws that rounding. So either the memory is off in the pair, or the bound carries a rounding floor much like the one worked out under C (more for two pictures, less for averaging three channels: an estimated 8 to 11 allowances for one pixel, by the noisiest kind of pixel as there). The memory's let-go test is a threshold too.

**Cannot see:** a fault in how the guide *learns* when a lamp is lit, which is most of what is new in the mode; a fault in the memory, if it is off. The picture tested is not the mode as written.

**A variant**, after the first form in [3] (own): one guide taught by both pictures together as they go. It keeps the learning in the test, and needs more seams than B, since two renderers would have to share a guide every frame.

**A relative, not proposed for this:** making the draw continuous, by using what is left of the random number inside its bin to place the ray, would shrink the jumps at a bin's edge to jumps between neighbours in the table. It changes the engine's pictures for a test's sake and does not remove the parting.

### C. The lamp's light told by its colour

**The idea** (own, after the tags of [11]). In this building every surface is one grey (0.5, not metal), the ground is neutral, the sun is white, W = (1, 1, 1), and the sky is S = (0.55, 0.70, 0.90). Light that never met the lamp is therefore some mixture of S and W, whatever its path. Take

    t = (-0.20, +0.35, -0.15),  at right angles to both S and W.

The product of t with a pixel's colour is zero for every such mixture. For a green lamp (0, L, 0) it is 0.35 L. So **a dark pixel's product with t, over 0.35, is the lamp's light in that pixel, in one picture**.

**Why noise does not enter.** The guided mode's noise is in *which* rays are drawn, and a ray carries all three channels together. In the shaders read, every weight, direction and history decision is one number, taken from luminance, and applied to the three channels alike: the guide learns luminance (`gi_update.slang:543`), the mixture's weight is a scalar (:523), the fold's rate, spread and change test are scalars (:941-988), and so are the read's weights (`gi_cache.slang` 471-635). The noise moves a dark pixel within the plane of S and W and cannot lift it out. The channels are a perfect pair, inside one picture. What lifts it is arithmetic done a channel at a time: rounding, the clip at 15.99 times the sky, and a clamp at zero.

**Draws.** The lit picture, with a green lamp at intensity 3 / 0.7152 = 4.19 so that its luminance, and so what the guide learns, is today's. And the lamp-down picture, whose products with t must be zero: it is the **null**, and it measures the rounding floor. Both are drawn already. No added frames of the renderer, and no pairing between them is needed.

**Seam.** None in the engine. In the test (`gi_leak_tests.cpp`):

- the three channels kept, where `mean_of_channels` (509-517) averages them today;
- the mean and block checks taken from luminance, so that a green lamp of today's luminance counts in them as today's white one does;
- **a reference for the green lamp.** `truth_of` (531-566) draws one a view, with the white lamp, for every mode. It has to stand in for the direct light as well as for the whole, since the lit room's second check subtracts the direct light (852). Either one more is drawn for this mode, or the white one's lamp light is scaled channel by channel, which every surface being one grey allows (own, to be checked once against a drawn one);
- `renderer.ambient.highlight` pinned off (below), and which face each pixel sees kept beside its room, for the classes below.

**Statistics.** Sizes below are for a white lamp of the same luminance, so that they compare with today's allowance.

- *The capture's half floats*: at most about 1/1,430 of the pixel's light, against today's 1/819.
- *The cells' half floats, under the memory.* Each fold rounds each channel by chance to one of two neighbouring halves, a variance of a sixth of a step squared on average. Sixteen frames of ordinary history hold about 1.4 steps squared of it, and the 15 or so frames after the first 48, when the memory is let grow, add at most 2.5: about 2 steps for a cell with a full history. A cell that takes one or two samples a frame is still filling after 96 steps and holds about 5.4 steps squared, 2.3 steps. A step is between 1/2,048 and 1/1,024 of the value, by where the value lies between two powers of two.
- *One rounding is left out of the floors below.* Each sample is stored to 1/1,024 of the sky's luminance, a channel at a time (`gi_update.slang:546`). At the rooms' mean brightness that adds an estimated 2e-04 to 3e-04 of a pixel's light, which is nothing beside the rest. Where a cell's light is near a fiftieth of the sky's and its samples are few, it adds about 1.3e-03. It grows as the pixel darkens, so the darkest class is one to watch.
- *The worst step, worked out.* Channels c, their steps u, the pixel's light p their average, and N the steps squared held. The floor is sqrt(N) x sqrt((0.20 u_r)^2 + (0.35 u_g)^2 + (0.15 u_b)^2) x (0.7152 / 0.35) / p, the last factor turning the green reading into a white lamp of the same luminance.
  - White light, every channel just over a power of two: c = (1, 1, 1), every u = 1/1,024 = 9.77e-04, p = 1. The middle root is 0.430 x 9.77e-04 = 4.20e-04; times 2.043 it is 8.58e-04. A full history (N = 3.9) gives 1.975 x 8.58e-04 = **1.7e-03**, a cell still filling (N = 5.4) 2.324 x 8.58e-04 = **2.0e-03**.
  - The sky's colour, green just over a power of two: c = (0.786, 1, 1.286), u = (4.88e-04, 9.77e-04, 9.77e-04), p = 1.024. The middle root is 3.84e-04; times 2.043, over 1.024, it is 7.67e-04. That gives **1.5e-03** and **1.8e-03**.
  - A dark room's light is a mixture of the two, and no mixture is worse than the white.
- **So the floor is not one number.** Through t, as a fraction of the pixel's light, all of it estimated:

| Kind of pixel | Floor s (standard deviation) | Threshold if s were the noisiest, 5.2 s + 1/1,430 + 1/4,096 | One-pixel leak found 9 times in 10, + 1.28 s | In allowances |
|---|---|---|---|---|
| Its read blends the equivalent of four cells, a middling step | 0.6e-03 | 0.41 % | 0.48 % | 4 |
| One cell, a middling step | 1.2e-03 | 0.72 % | 0.87 % | 7 |
| One cell, the worst step, the sky's colour | 1.5e-03 | 0.87 % | 1.07 % | 8.7 |
| One cell, the worst step, white light | 1.7e-03 | 0.98 % | 1.20 % | 9.8 |
| One cell still filling, the worst step, the sky's colour | 1.8e-03 | 1.03 % | 1.26 % | 10.3 |
| One cell still filling, the worst step, white light | 2.0e-03 | 1.13 % | 1.39 % | 11.4 |

- *Why not one figure a room.* If, say, a tenth of the pixels are at 1.3e-03 and the rest at 0.6e-03, their pooled deviation is 0.70e-03. 5.2 of that is only 2.8 of the noisy pixels' own, or 3.3 with the capture's rounding added, and about 0.4 false reds are to be expected a view (0.1 to 0.4 for a noisy share of 5 to 25 %), not 0.001.
- **The bound, therefore, is one threshold for every pixel, taken from the noisiest kind**: 5.2 times the largest s, plus the capture's 1/1,430 and the 2^-12 for light too faint to test (below). No pixel then has a chance over 1.0e-07 by noise. Over a room that is at most 2,351 x 1.0e-07 = 0.0002 beside and 7,541 x 1.0e-07 = 0.0008 above, and **at most 0.001 over the view**. It is less in fact, since most pixels are quieter and the capture's term is slack. Two things are assumed: tails no longer than normal, and an s that is not too small. An s 10 % too low would make it about 0.01 before the slack. The first stage can check the second and only part of the first (section 7).
- **The smallest one-pixel leak seen is then about 1.1 to 1.4 % of the pixel's light, 9 to 11 of today's allowances (estimate).** With the noisiest kind at 1.8e-03 to 2.0e-03, the one threshold is 1.03 to 1.13 %; a quiet pixel (0.6e-03) adds 0.08 % to be found 9 times in 10, the noisiest 0.23 to 0.26 %. **So the lit picture misses the 1 % asked in section 1, narrowly.** It would take a noisiest floor under about 1.4e-03 to meet it, and a null that quiet does not lower the bound by itself (next point). By estimate the picture at twice the lamp meets it (below). The flight's two pixels were at 13.6 and 45.6 allowances, a block's reach is 256 where its pixels are alike and about 520 for the darker pixel of section 1.
- *The null picture checks the estimate, and can raise it*, by **class of pixel**: the room, the face of the room, and the brightness within a doubling, all of which the test can know. It cannot know how many cells a read blended, so a class may still mix kinds; that is why the threshold's s is the larger of the largest spread the null shows in any class and **the table's last row ("One cell still filling, the worst step, white light", 2.0e-03)**. Taken from the middling row instead, it would stand under 4 of the noisiest pixels' own deviations, and the fault of the pooled figure would be back. Rounding errors are bounded and many are summed, so their tails should be short; but their size differs about threefold between pixels, so they are pooled within a class of like pixels and never over a room. If the classes prove even, each may be held to its own s, and the quiet ones then see about 0.5 %.
- *Light too faint to test.* Today's bound also allows 2^-12 of the pixel for a lamp the resolve adds without a shadow ray (`renderer.shadow.light_tolerance`). C's bound adds the same, 0.02 %, or the case sets the tolerance to 0.
- *A thin line* of 16, by the same windows as in A, the noisiest kind's floor and no capture rounding: 0.3 to 0.5 % of a pixel's light, about 2 to 4 allowances, **if pixels are near independent**. At 6 m a pixel spans about 2.6 cm and a read leans on cells up to 20 cm, about 7 pixels. If the rounding is shared over patches that wide the figure is about 0.7 to 0.9 %, 6 to 7 allowances. All estimates.
- **The lamp's strength is a lever.** With no pair to protect, a stronger lamp leaves the floor where it is, because the floor belongs to the dark room's own light, and a leak grows with the lamp. The block measure already draws the lamp at twice, so that picture, drawn in the same green at 8.39, can be read by colour too, at no added frame: a leak of 0.6 to 0.7 % for today's lamp, which meets the 1 % (5 to 6 allowances, estimate; 5.3 standard deviations in place of 5.2, for twice the tests). Its reference is twice the lit one's. The lever is not wholly free. A stronger lamp teaches the guide in room A something else, so it is another state of the mode. And a sample is clipped, a channel at a time, past 15.99 times the sky (`k_gi_ratio_max`), which a green lamp meets 1.4 times sooner than a white one of its luminance.

**Cannot see:**

- **Lamp light that crosses as a number and not as a colour.** Where the memory lets go, the old mean is scaled by a ratio of luminances (`gi_update.slang:985`). A fault that raised a dark cell's level through a scalar would brighten it in the sky's own colours. The room's mean and the block measure on lit minus down still watch for that, so **C joins them and does not replace them**. Computed from luminance rather than the channels' average, they keep their strength under a green lamp.
- A leak of the sky or the sun. No measure here asks that.
- Anything in a building with coloured surfaces or a scene that names a sky: their light leaves the plane. The case is grey and names none, and has to stay so. A coloured case would need A, or a tag in the engine.
- A sample's faint light under half a fixed-point unit (1/2,048 of the sky) where the ray brought nothing else. Today's measure is blind to it too.

**The specular ambient.** With `renderer.ambient.highlight` off, its default (`highlight_occlusion.cpp:11`), the resolve's specular ambient is the ambient times a neutral number for a grey dielectric (`brdf_f0`, `brdf.slang:75`), and stays in the plane. With it on, three ambients are divided and multiplied channel by channel (`highlight_ambient`, `visibility_resolve.slang:1172-1181`) and leave the plane, by an estimated 1e-04 of the light. That would be a steady offset, the same in both pictures and **under** the floor: it would show in the null's mean and turn no pixel red. So the case pins the switch off, and the first stage prints the null's mean.

### Others looked at

- **A tag carried by the light itself**, as [11] does: the lamp's share as a fourth channel through the samples, the cells and the resolve. Exact for any colours. But the cell's 32 bytes are full, and it is a second picture's worth of plumbing for one test.
- **Counting instead of comparing**: a counter of rays from a dark room whose hit was lit by the lamp unblocked. No noise at all, and it names the ray. It needs a counter and a notion of rooms in the shader, and it misses a leak through the *cache's* cells, which is the leak the case was built for.
- **The lamp alone, with no sky.** Not possible as the cache stands: it stores light as a ratio to the sky's and skips a point where that is zero (`gi_update.slang:457-458`).
- **Sampling only the paths the lamp touches** [4]: a new integrator, which would test itself and not the cache.

## 5. Side by side

One view, the guided mode. Today: 256 frames, of which the measure itself needs 192.

| | A. Re-draws, m = 8 | B. Guide held | C. Lamp's colour | Today's blocks |
|---|---|---|---|---|
| Frames | 1,024 (896 with relabelling, m = 7) | 192 | 128, or 192 with the lamp at twice; all drawn already | 192 |
| Engine seam | A seed or clock offset | Freeze flag, reset that keeps guides, lamp change or passing the guide table from one renderer to the other | None; work in the test, and a green reference | None |
| One pixel, in allowances | About 9 to 52, by room (from an assumed d) | 1 with the memory off, or about 8 to 11 with it on (estimate) | About 9 to 11, which misses 1 % (8 allowances) narrowly; about 5 to 6 for today's lamp from the picture at twice the lamp (estimates) | 256 where the block's pixels are alike; about 520 for the darker pixel of section 1 |
| Thin line, a pixel of 16 | About a third of its one-pixel figure (d known, pixels near independent) | As one pixel | About 2 to 4 (estimate, if pixels are near independent; 6 to 7 if not) | 16 where the block's pixels are alike |
| False red a view | 0.001 by the quantile; heavy tails can break it | None by chance if rays pair | At most 0.001, if the noisiest kind's floor is right | Not derived |
| Tests the mode as written | Yes | No | Yes, under a lamp no scene ships | Yes |
| Blind to | Small leaks | The guide's learning | Scalar crossings, coloured scenes | One pixel, thin lines |

## 6. Recommendation (this page's, not chosen)

**C, with the room's mean and the block measure kept beside it.** B and C both take the re-draw's noise out of the question instead of measuring it. Of the two, C is the one that tests the mode as written, and it adds neither a renderer frame nor an engine seam.

Taking the bound from the noisiest kind of pixel, and not from a room's pooled figure, puts C's one-pixel reach at 9 to 11 allowances, 1.1 to 1.4 % of a pixel's light, and not at 3 to 7. **That misses the 1 % target narrowly**; the picture at twice the lamp meets it by estimate, at 0.6 to 0.7 %. The recommendation stands: C's reach is still under both red pixels of the flight and some 22 to 28 times sharper than a block whose pixels are alike (about 46 to 57 times for the darker pixel of section 1, an estimate). Beside, A might come near it (9 to 17), at eight times the frames and with a seam; above, it does not (28 to 52).

**Against B.** B with the memory off would see one allowance, about ten times finer than C, and is declined all the same: it needs three seams in the engine (a freeze for the guide, a reset that keeps the guides, and a lamp that can change or a guide handed over), and it does not test the mode as written, because it leaves out how the guide learns and the memory, which are what is new in it. With the memory on its reach is about C's, and it still leaves out the learning. A target much finer than about 1 % of a pixel's light would change this choice.

What would change it:

- **A leak well under 1 % in one pixel has to be found.** C cannot do that at the floor estimated here. B with the memory off can, and is then worth its seams.
- **The noisiest class's floor is over about 2.9e-03 of a pixel's light**, half as much again as is estimated. Then even the picture at twice the lamp misses 1 % (the lit picture alone misses it from about 1.4e-03, which the estimate for the noisiest kind is already over). Or the null is not centred on zero, and something in the chain is not linear in colour and has to be found first.
- **The memory is dropped from the guided mode.** B's bound is then today's allowance, and its seams may be worth having. C's floor falls too, by how much is not worked out.
- **The case has to hold for a coloured scene or a named sky.** C falls, and A with a seed setting is the general answer.
- **A seed setting arrives for another reason.** Then a small A (three or four re-draws, the spread smoothed or pooled) is a cheap second opinion on C.

## 7. A first stage

The smallest thing worth flying, in the leak case alone:

1. In the guided mode's 6 m view, make the lamp (0, 1, 0) at 4.19, keep the three channels, and compute each dark pixel's product with t for the lit and the lamp-down picture, and for the one at twice the lamp (green, at 8.39). Pin `renderer.ambient.highlight` off.
2. **Print, and hold nothing yet**: for each room, and for each class of pixel in it (the face, the brightness within a doubling), the three pictures' products as a fraction of the pixel's light: the count, **the mean, which is an offset and should be zero**, the spread about it, the largest, and the largest over the spread. The null's figures are the floor; the lit pictures' should be the same. A class of some hundreds of pixels whose largest passes about 4.5 of its spread is not one kind of pixel. Watch the darkest class, for the samples' own rounding (section 4, C). **This tests the tails only to about 4 deviations**: two pictures of 9,892 pixels reach no further and a third adds little, and the bound stands at 5.2. So the stage can show a false red more frequent than about 1 in 7,000 a pixel, and not that it is as rare as the 1 in 10 million the bound needs. That the rate is 0.001 a view rests, beyond 4 deviations, on the argument that rounding errors are bounded and many are summed.
3. Print the same for the mode that lights hits through walls, which must be far over in both rooms, in the lamp's colour. That mode has neither the guide nor the memory, so print also the lit room's product in the guided mode beside the reference's.
4. On the CPU, add a leak of 1.4 % to one pixel of the noisiest class, and of 0.5 % to a line of 16, in a copy of the captured picture, and print whether the bound and the windows' sum find them. **This proves the bound's arithmetic only.** That a lamp's light keeps its colour through the samples, the cells and the resolve is shown by step 3.
5. Draw the green lamp's reference once, and print how far the white one, scaled channel by channel, stands from it.

Only then the check: a dark pixel's product is at most the reference picture's own product there (for the same green lamp), plus the capture's rounding, plus the 2^-12 for light too faint to test, plus 5.2 times **the floor of the noisiest kind of pixel, not the room's pooled figure**: the larger of **the last row of section 4's table for C ("One cell still filling, the worst step, white light", 2.0e-03)** and the largest spread the null shows in any class. By today's estimate that finds a leak of 1.1 to 1.4 % and so misses the 1 % target narrowly; held on the picture at twice the lamp as well, at 5.3 in place of 5.2, it would meet it. The planted pixel stays in the case, so its arithmetic is held and not only claimed.

It adds no renderer frames to the guided mode, and one reference. Drawing the unguided mode with the green lamp once as well would show how much of the floor comes with the memory, the guide and the measured read together.

### The first stage is written (2026-12-29)

The five steps above are in `systems/renderer/tests/gi_leak_tests.cpp` (`say_the_lamps_colour`), at the end of the 6 m case's guided mode and of its mode lit through walls. **It was built on 2026-12-31 and has not been run, so no figure on this page is measured yet**, and none will be until a run on a card. It prints and holds nothing. Only what the reading rests on is required, among it the tint at right angles to white and to the sky, grey surfaces, a neutral ground, no named sky, one lamp, every room in the picture and some light in a dark one.

**It draws more than the line above says.** That line had the green lamp take the white one's place; the case's checks stay as they are, on the white lamp, so the green pictures stand beside them: two in the guided mode (the lamp, and twice it), one in the mode lit through walls, 64 frames each, 192 in all, and one reference with its picture of no bounce. The null costs nothing: it is the case's own lamp-down picture, whose lamp is white and so in the plane as well.

What it prints, and the question each answers:

| Printed | Question |
|---|---|
| A KIND OF PIXEL: for the null, the green lamp and twice it, the mean, the spread, the furthest and that over the spread, by room, face and doubling of light | The floor by class; whether the null is centred on zero; the tails, to about 4 deviations |
| The same for the mode lit through walls, which has no memory, no guide and no measured read | How much of the floor comes with those three together: the two nulls' difference, which cannot be laid to the memory alone |
| KINDS LEFT OUT: the classes under 30 pixels, with their counts and spreads | What the cut below removed |
| LINES OF 16: how much of the pixels' spread a line's mean keeps, 0.25 if they are independent | How far neighbours share the floor |
| THE FLOOR: the noisiest class and the bound it would give | Whether 2.0e-03 was too small an estimate |
| Each picture and dark room: the pixels past that bound, the most one shows, the line with the most | Nothing in the guided mode, or a leak; both rooms far over in the mode lit through walls |
| THE LAMP'S COLOUR: each room's gain in red, green and blue, and the one picture's reading | Whether the colour survives the cache, and the guide |
| THE REFERENCE: the green lamp's beside the white one's scaled, whole and with no bounce, and the renderer's own | Whether the scaled one can stand in |
| A LEAK PLANTED: 1.4 % in a pixel, 0.5 % along a line of 16 | The bound's arithmetic, and nothing else |

The bound printed is the larger of 2.0e-03 and the null's noisiest class, times 5.2 (5.3 for twice the lamp), plus 1/1,430 and 1/4,096. The noisiest class is taken from those of 30 pixels or more: a spread over n pixels is uncertain by about 1/sqrt(2(n - 1)) of itself, 71 % at two pixels and 13 % at thirty, so a tiny class could be the noisiest by chance. With no class that large the bound rests on 2.0e-03 alone and no leak is planted. It leaves out the reference's own reading, which is printed beside it. The line's is 5.45 floors, times what a line's mean keeps, and never under a quarter. A reading at twice the lamp is of twice the lamp: half of it is today's.

## 8. What stays open

- The floor of C, how it differs between kinds of pixel, and how far neighbours share it: the first stage's whole question.
- The floor's tails past about 4 deviations, and with them the false-red rate itself, which the first stage cannot show.
- Whether the write to a half-float target rounds to the nearest, as the capture's 1/1,430 assumes.
- d, the noise of a true re-draw, and whether it is normal. No setting can draw one today.
- What makes the *first* difference between the two pictures. One candidate is a blocked lamp's remainder of about 6e-08 of its light in `hit_lamps` (`hit_shade.slang` 230-288). C neither needs the answer nor gives it.
- The unexplained 0.26 to 0.59 % of guided walls under the sky. None of the three ways tests it.
- Whether the 70 m and 450 m views, whose cells are 40 cm and 3.2 m, have the same floor. At 6 m the read already leans on 20 cm cells, so a floor comes in patches there as well; larger cells make the patches larger.
- A published leak measure with a stated false-alarm rate. None was found.

## 9. Sources

Nothing is copied from any of them. The PDFs were read as text.

1. P. Glasserman, D. D. Yao, "Some Guidelines and Guarantees for Common Random Numbers", *Management Science* 38(6), 1992. The PDF on the first author's university page. Read in part: sections 1 to 2.3, the start of 3, the opening of 6. Copyright 1992 The Institute of Management Sciences. Taken: when shared numbers help, and what a jump costs.
2. A. B. Owen, *Monte Carlo theory, methods and examples*, the chapter on variance reduction, section 8.6 and its end notes. The author's site. Read in part. Copyright the author, not to be redistributed without permission. Taken: the variance of a paired difference, and losing step.
3. S. Chen, Y. Yang, M. Morales, S. Zhang, "Algorithm for branching and population control in correlated sampling", arXiv 2307.15203, 2023. Read in part: the introduction, the background and the algorithm. arXiv's non-exclusive licence. Taken: what parts two runs, and runs made to follow common decisions, in three forms.
4. B. Xu, T.-M. Li, I. Georgiev, T. Hedstrom, R. Ramamoorthi, "Residual path integrals for re-rendering", *Computer Graphics Forum* 43(4), 2024, arXiv 2406.16302. Read in part: abstract, introduction, related work, the comparisons' set-up. CC BY 4.0. Taken: the same random sequence as the baseline for a difference, and the difference as its own integral.
5. T. Günther, T. Grosch, "Consistent Scene Editing by Progressive Difference Images", *Computer Graphics Forum* 34(4), 2015. The university's record page only, with the abstract; the paper itself was not read. No terms stated there. Taken: that it exists and what it sets out to do.
6. K. Subr, J. Arvo, "Statistical Hypothesis Testing for Assessing Monte Carlo Estimators: Applications to Image Synthesis", Pacific Graphics 2007. The first author's page. Read whole. No terms seen in it. Taken: tests of mean and variance, averages for normality, steering and estimating with the same samples (their citation for that was not opened).
7. A. Jung, J. Hanika, C. Dachsbacher, "Detecting Bias in Monte Carlo Renderers using Welch's t-test", *Journal of Computer Graphics Techniques* 9(2), 2020. The authors' institute page. Read nearly whole. CC BY-ND 3.0. Taken: tiles, the failure per pixel, a scene whose tiles are far from normal, correlated inputs, testing a reference against itself.
8. NIST/SEMATECH *e-Handbook of Statistical Methods*, section 7.4.7.3, Bonferroni's method. Read whole, one page. No terms stated on it. Taken: the inequality.
9. T. E. Nichols, A. P. Holmes, "Nonparametric Permutation Tests for Functional Neuroimaging: A Primer with Examples", *Human Brain Mapping* 15, 2001. An author's institute page. Read in part: the largest statistic, clusters, exchangeability, the smoothed spread, the number of relabellings, the comparison with Bonferroni. Copyright 2001 Wiley-Liss. Taken: the relabelling test, its limits, and the smoothed spread.
10. A. B. Owen, Y. Zhou, "The square root rule for adaptive importance sampling", arXiv 1901.02976v2, 2019. Read in part: abstract, introduction, notation, the start of section 4. arXiv's non-exclusive distribution licence. Taken: unbiased and uncorrelated rounds, and the warning on estimated weights.
11. D. B. Pelowitz and others, "MCNPX 2.7.0 Extensions", Los Alamos report LA-UR-11-02295, 2011, section 2.1. Read in part: that section's first two pages. Approved for public release, distribution unlimited. Taken: a score split by where its particle was made.
12. Z. Majercik, J.-P. Guertin, D. Nowrouzezahrai, M. McGuire, "Dynamic Diffuse Global Illumination with Ray-Traced Irradiance Fields", *Journal of Computer Graphics Techniques* 8(2), 2019. The journal's low-resolution PDF. Read in part: every passage on leaking. CC BY-ND 3.0. Taken: how a leak is shown, and that no number is given for it.
