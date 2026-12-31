# Motion blur: a shutter, what an eye sees of it, and the published ways of drawing it (R476, 2026-12-24)

**What this page is.** The first step of roadmap R476: the research and the numbers a motion-blur pass is to be written from. Read and derived; nothing was built, run or measured for it. Every figure is one of three kinds, and says which: **read** at a source of section 2, **derived** here by arithmetic that is shown, or **measured earlier** by this project and cited to its page. A place where no figure was found says so, and nothing is filled in by eye.

## 1. What the row needs answered

1. How long is a shutter open, by frame rate and by convention, and how long a smear does that draw?
2. At what length does a smear become visible, and at what length does it trouble a viewer?
3. How do the frame rate and the time a display holds a frame change what is needed?
4. When does blur help, when does it harm, and who has measured it?
5. Which published methods draw it from one frame's colour, depth and motion, at what cost, and where does each fail?
6. What does a traced reference do instead, so that a pass can be judged against it?
7. What does the engine already hold that such a pass would read, and what does that input not follow?

## 2. The sources

### Read

"PDF" means the file was saved and read as text; figures inside its pictures were not seen, so a value that exists only in a plot is not on this page.

| Key | Source | Read at, and how | Terms as read |
|---|---|---|---|
| G14 | J.-P. Guertin, M. McGuire, D. Nowrouzezahrai, *A Fast and Stable Feature-Aware Motion Blur Filter*, High-Performance Graphics / Computer Graphics Forum, 2014 | mail.casual-effects.com (an author's site), PDF, whole, with its appendix's listing read and not followed | © 2014 the authors, Eurographics Association and John Wiley & Sons |
| N11s | F. Navarro, F. J. Serón, D. Gutierrez, *Motion Blur Rendering: State of the Art*, Computer Graphics Forum 30(1), 2011 | graphics.unizar.es, PDF, to its conclusions, the passages on single primitive types skimmed | © 2011 the authors, Eurographics Association and Blackwell |
| N11p | F. Navarro, S. Castillo, F. J. Serón, D. Gutierrez, *Perceptual considerations for motion blur rendering*, ACM Transactions on Applied Perception 8(3), 2011 | graphics.unizar.es, the authors' preprint, PDF, whole | © ACM; personal and classroom copies permitted |
| T22 | Y. W. Tan, X. Cui, A. Bhojan, *Hybrid MBlur: A Systematic Approach to Augment Rasterization with Ray Tracing for Rendering Motion Blur in Games*, GRAPP 2022, 115–125 | www.scitepress.org, PDF, sections 1 to 6 | © 2022 SCITEPRESS, all rights reserved |
| R08 | G. Rosado, *Motion Blur as a Post-Processing Effect*, chapter 27 of *GPU Gems 3* | developer.nvidia.com, the fetch tool's answer only | none stated in the answer |
| ITU | Report ITU-R BT.2246-7, *The present state of ultra-high definition television*, October 2020, §3.2.4 | www.itu.int, PDF, that section | © ITU 2020, all rights reserved |
| W83 | A. B. Watson, A. J. Ahumada, J. E. Farrell, *The Window of Visibility*, NASA Technical Paper 2211, 1983 | ntrs.nasa.gov, PDF (a scan's recognised text) | a work of the US government; no terms line of its own was read |
| W12 | A. B. Watson, *Frame Rate and Human Vision*, SMPTE Annual Technical Conference, 2012 (slides) | ntrs.nasa.gov, PDF | "Work of the US Gov. Public Use Permitted" |
| J15 | P. V. Johnson, J. Kim, D. M. Hoffman, A. D. Vargas, M. S. Banks, *Motion artifacts on 240-Hz OLED stereoscopic 3D displays*, Journal of the SID 22/8, 2015 | escholarship.org, PDF, whole but for its last page | © 2015 Society for Information Display |
| C19 | A. Chapiro, R. Atkins, S. Daly, *A Luminance-aware Model of Judder Perception*, ACM Transactions on Graphics 38(5), article 142, 2019 | achapiro.github.io (an author's site), PDF, to its appendix | © 2019 ACM; personal and classroom copies permitted |
| D20 | G. Denes, A. Mikhailiuk, A. Jindal, R. K. Mantiuk, supplementary to *A perceptual model of motion quality for rendering with adaptive refresh-rate and resolution*, ACM Transactions on Graphics 39(4), article 133, 2020 | www.cl.cam.ac.uk, PDF, whole; **the paper itself was not opened** | © 2020 the authors, licensed to ACM |
| S13 | L. Sharan, Z. H. Neo, K. Mitchell, J. K. Hodgins, *Simulated motion blur does not improve player experience in racing game*, Motion in Games 2013, 149–154 | people.csail.mit.edu, PDF | no terms found in the text |
| B17 | P. Budhiraja, M. R. Miller, A. K. Modi, D. Forsyth, *Rotation Blurring*, arXiv:1710.02599, 2017 | arxiv.org, PDF, whole | none in the text; the host's terms not read |
| SJ | Summary of S. Daly and others' study isolating judder, on the SMPTE's site | www.smpte.org, the fetch tool's answer only | none stated in the answer |
| RC | RED Digital Cinema, a cinema camera's operation guide, v7.4, 2021 | docs.red.com, the fetch tool's answer only | © 2021 RED.COM, all rights reserved |
| SM19 | M. Šmíd, J. Matas, *Rolling Shutter Camera Synchronization with Sub-millisecond Accuracy*, arXiv:1902.11084, 2019 | arxiv.org, PDF, by search of its text for the row times | none found in the parts read |

### Not opened, and pinning nothing

| Work | What answered |
|---|---|
| McGuire, Hennessy, Bukowski, Osman, *A reconstruction filter for plausible motion blur*, 2012 | the author's page gave no text; the PDF is over the fetch tool's size limit. Known here through G14 and T22 |
| Guertin, Nowrouzezahrai, *High Performance Non-linear Motion Blur*, 2015 | the publisher's library refused |
| Oberberger, Chajdas, Westermann, *Spatiotemporal Variance-Guided Filtering for Motion Blur*, 2022 | over the size limit |
| Zeng, Liu, Yang, Wang, Yan, *Temporally Reliable Motion Vectors for Real-time Ray Tracing*, 2021 | the paper is over the size limit; the author's page gives the abstract only |
| J. Jimenez, course talk on post-processing, SIGGRAPH 2014 | the author's page is an overview; the slides (408 MB) were not fetched |
| Cook, Porter, Carpenter, *Distributed Ray Tracing*, 1984 | the studio's library address leads to a landing page. Known here through N11s and T22 |
| Stengel and others, perceptual motion blur by temporal video filtering | one host timed out three times, the other's certificate did not verify |
| Denes and others 2020, the paper | over the size limit |
| Selfridge, Noland, Hansard 2016; Mackin, Noland, Bull 2017 (blur and strobing by frame rate) | both universities' repositories refused |
| Burr and Morgan 1997 (moving edges look sharp) | one host asked for a check against robots, the publisher refused |
| Watson 2010, display motion blur | the host timed out twice |

## 3. What the sources say

### 3.1 The shutter

**Notation used on this page.** f is the frame rate in frames a second; α the shutter angle in degrees; T = α / (360 f) the exposure in seconds; v a point's speed across the picture in pixels a second; m = v / f the pixels it moves in a frame, which is what the engine's motion buffer holds; and L the length of the smear in pixels:

L = v T = m α / 360

A shutter angle is thus the smear as a fraction of the frame's own motion, at any frame rate. The angle is defined that way at RC (exposure times frame rate times 360), whose range is 1° to 360° and whose default is 180°. C19 defines it the same way: 180° is a sensor exposed for half the time there is.

| Angle | Exposure at 24 (read, RC; the 360° row by its equation) | at 30 | at 60 | at 120 | Share of the frame's motion |
|---|---|---|---|---|---|
| 45° | 1/192 s | 1/240 | 1/480 | 1/960 | 0.125 |
| 90° | 1/96 s | 1/120 | 1/240 | 1/480 | 0.25 |
| **180°** | 1/48 s | 1/60 | 1/120 | 1/240 | 0.5 |
| 270° | 1/32 s | 1/40 | 1/80 | 1/160 | 0.75 |
| 360° | 1/24 s | 1/30 | 1/60 | 1/120 | 1 |

The columns past 24 are derived.

- **Film and digital cinema**: 180° is the camera's default (RC). That it is film's convention as well is common knowledge that no standard read here states.
- **Television**: high-definition production has run at about 360° at the camera, with almost no hold at the tube display of its day, "because of technical constraints" (ITU). For 120 Hz the same report asks for a shutter of about a half to a third, 180° to 120°.
- **The curve of the exposure** is usually a box, open or shut. A mechanical shutter takes a finite time to open, and film and sensors answer non-linearly, which makes a real smear uneven and asymmetric; N11s finds little graphics work on it and gives no figure.

**Smear by speed, derived**, in pixels, at 180° (double it for 360°):

| Speed, px/s | 24 fps | 30 | 60 | 120 |
|---|---|---|---|---|
| 500 | 10.4 | 8.3 | 4.2 | 2.1 |
| 1,000 | 20.8 | 16.7 | 8.3 | 4.2 |
| 3,000 | 62.5 | 50 | 25 | 12.5 |

**What speeds are ordinary, derived.** With W pixels of width over a horizontal field φ, a camera turning at ω radians a second moves the picture's centre at ω (W/2) / tan(φ/2) pixels a second, and a point θ off the centre along the horizon 1/cos²θ times as fast. At W = 3840 and φ = 90° that is 33.5 px a degree at the centre and 67 at the edge: a turn of 90° a second is 3,016 px/s at the centre and 6,032 at the edge, or **50 and 101 px a frame at 60 fps**. At φ = 60° it is 58 px a degree at the centre.

**Rolling shutter.** SM19 fitted 0.0154 ms a row on a 3840 × 2160 network camera filming at 25 fps. Over 2,160 rows that is 33 ms (derived; hidden rows left out), most of its 40 ms frame, so a point crossing at 1,000 px/s would lean by 33 px from the top row to the bottom. It is one surveillance camera; no cinema camera's readout was found.

### 3.2 When a smear is seen

**Pixels and degrees, derived.** At a distance of d picture heights, one of 2,160 rows spans 1 / (2160 d) radians.

| Distance, picture heights | One pixel | Pixels a degree, at the centre | Width of a 16:9 picture |
|---|---|---|---|
| 0.75 | 2.1′ | 28 | 100° |
| 1.5 | 1.06′ | 57 | 61° |
| 3 | 0.53′ | 113 | 33° |

The ITU test's 32° a second is 1,920 px/s by its own two figures below, which is 1′ a pixel. **Its pixels are therefore this display's pixels at about 1.5 picture heights.** That is a reading and not a statement of the report's: it gives no viewing distance, picture size or number of viewers for the test, and does not say that the two exposures belong to its fastest speed. One minute a pixel is, though, the viewing it calls optimal, 1.5 heights for 3840 × 2160 (its table 1). Nearer, the limits in pixels fall; farther, they rise.

| What | Figure | Conditions | Source |
|---|---|---|---|
| Smear, limit of perception | 2 to 3 px on one picture, 1 to 2 px on another | a still slid in, held 3 s, slid out; 8, 16 and 32° a second; the moving part's sharpness judged against the still | ITU |
| Smear, limit of acceptance | 6 to 11 px | the same | ITU |
| The report's own indices | **1.2 px perceptible, 6 px acceptable** | the same as 1/1600 s and 1/320 s | ITU |
| Repeated images, unseen below | **5 to 10 px of motion a frame** | the report's own "might not be perceived" | ITU |
| Shutter times matched right by eye | in 86.25 % of trials; 0, 25 and 50 % of the frame the ones taken for one another | 16 people, a traced sphere at the middle of three speeds (5, 10 and 15° a second), 30 fps, 640 × 360 over 14.4° | N11p |

In degrees at 1′ a pixel, 1.2 px is 0.02° and 6 px is 0.1°. The report notes that its limits are a little stricter than earlier ones, because its viewers compared motion with stillness directly. The same smear was judged less severely as the speed rose. N11p's sphere at 10° a second moves 15 px a frame, a 7 px smear at half the frame and 15 at the whole (derived).

**Why blur can remove the need for more frames.** W83 models the eye as passing only a bounded window of spatial and temporal frequency, and a sampled motion as the true one plus copies spaced by the frame rate. The copies are unseen when

f ≥ w + v° u

with w the eye's temporal limit in hertz, v° the speed in degrees a second, and u the highest spatial frequency present, in cycles a degree: the least of the eye's own limit, the picture's, and w_s / v° where w_s is the temporal limit the shutter imposes. With the shutter's limit the third term is constant, so **a long enough exposure makes the needed rate independent of speed**; without it the need grows with speed for ever.

| Observer (W83, second experiment) | w | u | Rate needed at 10° a second with no blur, derived |
|---|---|---|---|
| one | 33.2 Hz | 17.0 cycles/° | 203 Hz |
| the other | 46.2 Hz | 11.0 cycles/° | 156 Hz |

The first experiment gave 33 and 30 Hz, and 13 and 6 cycles a degree. Two observers, 50 cd/m², 2 m, simple moving lines: an order of size and not a design number. W12's later fits (14.06 cycles/° with 47.6 Hz; 7.89 with 37.39) agree in size, and add that the window shrinks in dim light and towards the edge of vision.

### 3.3 The display's hold, and where the eye looks

An eye that follows a moving thing keeps it still on the retina, except that a display holds each frame in place while the eye moves on. J15 gives the smear, for one flash a frame, as

b = d v / f

with d the share of the frame the display is lit. **A display lit for the whole frame smears a followed object by the frame's whole motion m, exactly as long as a 360° shutter's smear, before any blur is drawn.**

| What | Figure | Source |
|---|---|---|
| Speed at which half the trials show some artefact, 60 Hz content | generally 10 to 20° a second | J15 |
| A display lit all the frame against half of it, eye following | artefacts at about half the speed | J15 |
| The same, eye held still | no significant difference | J15 |
| Speeds in broadcast pictures at home | under 10° a second in 40 % of scenes, 10 to 20 in 30 %, 20 to 40 in 30 % | J15, quoting a survey not opened |
| Eye's speed over the target's, about 20° a second | 0.57 to 0.64 predictable, 0.23 to 0.31 not; no difference across 16.5 to 165 Hz | D20 |

**What a drawn blur adds to a held one, derived.** Two box smears of lengths m and m α/360 one after the other have variances that add, so the followed object's smear, **its width taken as a standard deviation**, grows by √(1 + (α/360)²): **12 % at 180°, 41 % at 360°**, on a display lit for the whole frame. Other measures of the same smear differ widely: from end to end it grows by α/360, 50 % at 180°, and at half its height not at all. Which of them an eye judges by, no source read says. On a display lit for a quarter of the frame, the same 180° shutter multiplies the deviation by √5, 2.2, and the whole length by 3. So a low-persistence display is where a drawn blur costs a followed object the most.

The other half: for an eye that looks at something **still**, the display's hold does nothing for a thing going past, which jumps m pixels a frame; there the drawn blur is the only thing that joins the images. A renderer does not know which the eye is doing.

### 3.4 When blur helps and when it harms

| Question | What was found | Conditions | Source |
|---|---|---|---|
| Is a half-frame shutter liked better than a whole one? | 50 % preferred to 100 % in 70 % of trials; the votes 119–125 for 50 %, 78–96 for 75 %, 38–46 for 100 % | 21 people, 30 fps, as in 3.2 | N11p |
| How many samples a pixel until more is not seen? | 256, 384 and 512 not told apart by preference; 128 not told from 256 and 384, but from 512; 4 clearly worse | 10 people, the same pictures, path traced | N11p |
| Does blur improve play? | no significant effect on enjoyment, satisfaction, perceived speed, lap time or crashes; most players noticed it (10 of 11, 15 of 23). One experiment's enjoyment stood at p = 0.02, which its authors call a trend and not an effect | 57 people over the four experiments that varied it, a driving game, 29.97 fps, 43° wide | S13 |
| Does the shutter's angle reduce judder? | **not significant** (F = 0.23, p = 0.63) at 0, 180 and 360° | 10 people, pans of 2 to 6.6° a second, 24, 30 and 60 fps, 3 picture heights | C19 |
| The same question | judder falls as the angle grows, a small effect | conditions not in the answer | SJ |
| What does reduce judder? | the frame rate first (F = 1017.5), then brightness (249.8), then speed (154.9); little is left at 60 fps | the same; two more experiments, 12 and 11 people, found as little at 60 and at 120 | C19 |
| Repeated images, exposure fixed at 1/240 s, against 240 Hz | 1 grade worse at 120 Hz, 1.5 to 2 at 80, 2 to 2.5 at 60 | five-grade scale, sports, 20 to 170° a second | ITU |
| Does blurring turns reduce sickness in a headset? | mean score 51.4 to 42.1, **not significant** (p = 0.19); 8 of 15 better, 4 worse | a uniform blur driven by the mouse's acceleration, **not a smear along the motion** | B17 |

**Where they disagree.** C19 and SJ differ on the angle, and share an author. C19 measured pans of one grey picture no faster than 6.6° a second and averaged a single rating of "absence of smooth motion"; SJ summarises a study that set out to isolate non-smooth motion from the other parts of judder. Both put the frame rate far ahead. N11p's preference for 50 % is at 30 fps on a small picture, and its viewers disliked 100 % for lost detail and noise.

**The two ITU limits cannot both be met at 60 fps past about 600 px a second.** Acceptable sharpness wants v T ≤ 6 px and unseen repeats want v / f ≤ 10 px at the most. At 60 fps and 180° the first holds to 720 px/s and the second to 600 (derived). Above that a picture is either sharper and stepping, or joined and soft, and which is better is a preference the sources do not settle for 60 fps at this resolution. This counts the drawn smear alone: on a display lit for the whole frame, a thing the eye follows is already past 6 px at 360 px/s (derived from 3.3), with nothing drawn.

**A cinema rule of thumb**, quoted by C19 from a cinematographer's manual that was not opened: a pan should take at least about 7 s to cross the screen. At 3840 px that is 549 px/s, 23 px a frame at 24 fps and an 11 px smear at 180° (derived). C19's model puts 24 fps at 2.5 cd/m² level with about 31 fps at 10 cd/m²: a brighter screen needs more frames.

## 4. The published ways of drawing it, compared

**What every one of them approximates.** A pixel is the light that reached it averaged over the exposure, with each moment's own visibility. A method that has one finished picture has the light and the visibility of a single moment: it must guess what a moving thing uncovers, and it can move only what it has a vector for.

| Method | Inputs | Cost as published | Right | Wrong |
|---|---|---|---|---|
| **A. Average along the pixel's own motion** (R08) | colour, and depth with both frames' cameras, or a velocity | one pass; the number of reads is left to the caller, and no time is given | a camera moving through a still scene, away from depth edges | a moving thing's outline stays sharp and the thing looks shrunk (T22), since a still pixel beside it gathers nothing. From depth alone it knows the camera's motion only; R08 gives moving things a velocity of their own or masks them out |
| **B. Tiles and one dominant motion** (McGuire and others 2012, through G14 and T22) | colour, depth, motion | two small passes for the tile's and its neighbours' fastest motion, then N reads of each input a pixel | a moving thing smears past its outline over a still ground; a still thing in front stays sharp, by depth and speed weights | two motions in one neighbourhood: one direction wins; steps at tile edges; **thin things ghost**; turning things; features smaller than a tile |
| **C. B with two directions** (G14) | the same; a measure for each tile of how far its neighbours' directions spread was tried and left off | 720p 1.11, 1.41, 1.68, 2.18 ms at N = 19, 27, 35, 47; **1080p 1.96, 3.17, 3.77, 4.91 ms**; GTX 780, every pixel moving. One direction: 3.44 at 1080p, N = 35 | B's faults much reduced: half the reads go along the pixel's own motion, tile edges are dithered, depths are compared relatively | noise; about twice the reads for equal quality where all moves one way; straight, constant motion only; **shadows not handled** |
| **D. B with the background traced** (T22) | the same, plus rays behind the moving edge | RTX 2080 Ti: mask 0.33–0.38 ms, rays 0.59–0.65, tiles 1.43–1.48, gather 0.82–0.85; the picture's size was not found in the text | what the thing uncovers is the real background: 25.7 dB against 24.2 for B, SSIM 0.92 against 0.91, reference 200 rays a pixel | less transparent at the edge than the reference; one hidden layer; straight motion |
| **E. Average whole pictures over the shutter** (the accumulation buffer; N11s) | the scene at K moments | K frames; N11s shows 23 passes for one blurred picture | everything that moves: outlines, shadows, reflections, curves | distinct images where K is small for the smear; the cost |
| **F. A time for each ray** (distributed ray tracing, 1984; N11s, T22) | geometry that can be hit at any time in the exposure | 200 rays a pixel at 13 fps, against D's 205 (T22) | everything, with noise instead of repeats | noise; the structure has to hold motion |

**How each hard case fares**, B to D from their papers, the rest following from the definition above:

| Case | B, C | D | E, F |
|---|---|---|---|
| A moving thing over still ground | the smear outside the outline is right; inside it the ground is guessed from neighbours, which shows on a patterned ground | the ground is traced | right |
| A still thing in front of a moving ground | sharp, by the depth weight; the ground hidden at its edge is guessed | the same: the traced layer is the moving thing's background | right |
| A turning thing | C follows each pixel's own tangent; the arc is drawn as a chord | the same | right |
| A shadow or a reflection moving over a surface | **it takes the surface's motion**: still on a still floor, however fast its cause | the same | right |
| Thin things: a pole, a wire, a blade | ghosts in B; C better, its case a pole | not reported | right with enough samples |
| Fast start or stop | smears past where the thing was (G14) | not reported | right |

**The chord's error, derived.** A point at R pixels from the centre of a thing turning at Ω radians a second leaves the chord of its own exposure by at most R (1 − cos(ΩT/2)), nearly R (ΩT)²/8. A wheel of 200 px turning twice a second: 0.3 px at 60 fps and 180°, 4.4 px at 30 fps and 360°. That is the best a straight line can do, and a filter does not have that line: it has the last frame's motion, whose error is the next paragraph's.

**The error of a vector that looks back, derived.** With a constant acceleration of a pixels a frame a frame, the vector is the motion of the frame that has ended; the point a fraction s of a frame away is misplaced by a s (1 + s) / 2. A shutter that closes at the drawn moment (s from −0.5 to 0) is wrong by at most a/8; one centred on it (−0.25 to 0.25) by 0.16 a. For the wheel above, a is R (Ω/f)², 8.8 px at 60 fps, so the error is **1.1 px and 1.4 px at 180°**: at the 1.2 px limit already, and past it for a wider or faster wheel. At 30 fps and 360° it is 4.4 and 13 px. The two shutters differ also in where the smear lies by L/2, which matters where something unblurred is drawn over it.

**Parameters read, C** (G14, at 1280 × 720): 35 reads, a largest blur radius of 40 px, which is also the tile, and a neighbourhood whose longest reach is under half a pixel returned unblurred. The radius and that half pixel are both a reach **to each side** of the pixel, so the smear left out is up to 1 px long from end to end. Forty pixels is 1/32 of that width, so **120 px at 3840** covers the same share of the picture (derived). By section 3.1 a 90° a second turn at 60 fps and 180° smears 50 px at the edge, 25 to each side of a centred gather. The motion must be clamped by its length: clamping x and y apart turns fast motion to a diagonal.

**Cost carried to 3840 × 2160.** C's cost grew 2.24 to 2.25 times for 2.25 times the pixels at 27 to 47 reads (1.77 at 19), so there it goes as the pixels; at N = 35 a full frame at 3840 × 2160 is 290 million reads of each input (derived). **No published time here is a cost at 3840 × 2160 on today's hardware, and none pins a budget**: the figures are from cards several generations old, and with a radius three times as long the reads are farther apart. The engine's own has to be measured.

**With depth of field.** G14 tried both orders and found motion blur first a little better, on one difficult scene, by eye.

**A traced reference.** F is what the literature judges by; E reaches the same picture as K grows. For E the images stand L / K pixels apart, so K of at least L keeps them within a pixel, under ITU's 1.2 px (derived): 25 moments for a 25 px smear. N11p's viewers stopped preferring more at 256 samples a pixel in all, on smears of 7 to 15 px; a longer smear spreads the same samples thinner.

## 5. What the engine should take

| Name | Value | Range | Unit | From |
|---|---|---|---|---|
| Shutter angle, when no camera states one | 180 | 0 to 360 | degrees | preferred to 360 at 30 fps (N11p); a cinema camera's default (RC) |
| Smear drawn for a frame's motion m | m α / 360 | | px | 3.1, by definition |
| Smear not worth drawing | below 0.5 | to 1.2 | px, end to end | the low end is G14's number, which there is a reach to each side (1 px in all); the high end is ITU's limit of perception |
| Smear past which softness is objected to | 6 | 6 to 11 | px at about 1.5 picture heights (3.2), a followed thing's hold included | ITU |
| Motion a frame past which repeats may show | 5 | 5 to 10 | px a frame | ITU |
| Longest smear to each side | 120 | **to be measured** | px at 3840 wide | G14's share of the width; covers a 90° a second turn (3.1) |
| Reads a pixel | 35 | 19 to 47, **to be measured** | reads | G14's range |
| Moments for a reference made of whole pictures | at least the longest smear in px | | pictures | derived, section 4 |
| Samples a pixel in that reference, in all | 256 at least | | samples | N11p, for smears of 7 to 15 px at 640 × 360; the engine's own noise floor asks more (section 6) |
| Rolling shutter | **none proposed** | | | one surveillance camera is not a default |
| The exposure's curve | a box | | | the common practice (N11s); no measured curve was found |

**General rules the sources support.**

- The strength is an angle, a share of the frame's motion, and not a length: it then follows the frame rate as a camera's does. A game whose frame rate varies would see its smear vary with it; an exposure in seconds would not, and past the frame's own length would need motion the frame does not hold. Nothing read says which players prefer.
- Everything keys on a pixel's motion, depth and colour, so it holds for any asset.
- Blur is not shown to improve play (S13, at 29.97 fps; nothing read tried 60) and softens what the eye follows (3.3). That supports a switch that is off and a person's choice of strength; it does not support a claim of comfort.

**Where a budget decides**, and what to measure, at native 3840 × 2160 under traced primaries and shadows with the bounce on, reconstruction and accumulation off:

1. B against C at equal reads: C's second direction cost it about a tenth at 1080p (3.77 against 3.44 ms). Worth it where two motions meet, twice the reads for nothing in a plain camera turn.
2. The reads against noise. The published filters lean on an edge filter or a depth of field after them to hide their noise. **Here nothing after the pass may be counted on to do so**, so the reads are chosen on the pass's own picture.
3. The gather at 120 px a side against 60, for the cost of far-apart reads.
4. D's rays, only for edges whose uncovered ground is seen to be wrong.
5. The motion's own cost beside the pass's, since a frame with the switch off has neither.

## 6. What the engine already has

Facts read from the tree at `55eb8adda`. No design.

**The motion buffer** ([gfx](../subsystems/gfx.md#motion-from-the-visibility-buffer), `domain/gfx/include/domain/gfx/motion.h`, `domain/gfx/shaders/motion.slang`).

- One compute pass over the finished visibility buffer, a thread a pixel. A `u32` a pixel of two half floats: **the pixels the surface point moved since the last frame**, x right, y down, with neither frame's sub-pixel offset (motion.h:10). The point was at `pixel - motion`. `k_motion_invalid` (motion.h:38) is a point that was behind last frame's camera.
- The unit is **pixels a frame**: neither pixels a second nor a shutter's smear. A pass is handed the frame's step as `FramePassContext::dt_s` (`systems/renderer/include/systems/renderer/frame_pass.h`:134).
- Its step is 1/128 px under 16 px of motion and 1/16 px under 128 (gfx.md:723); the tests hold 0.02 px, and measured 0.0032 on a skinned bar and 0.0024 on a swaying palm at worst (renderer.md:9107).
- It is one straight vector looking back. Nothing says how the point curved, or where it goes next.

| Followed | Not followed |
|---|---|
| the camera, over every still surface and the sky | a streamed world's tail instances that move between frames: they carry the camera's motion (renderer.md:8904) |
| rigid instances the host moves, up to 4,096 (renderer.md:8902) | a moved instance past that number |
| skinned, morphed and swaying vertices, through a second write of the pool (renderer.md:8913) | the same at three frames in flight, whose own motion is not measured (renderer.md:9006) |
| | a moving terrain's levels, the dunes in time-lapse (renderer.md:8924) |
| | anything no visibility word names: smoke, cloud and fog drawn by a frame pass |
| | a shadow, a reflection or a moving pattern on a surface: the pixel has the surface's motion |

The last two rows follow from the pass reading the visibility buffer alone. A frame marked `history_reset`, a cut or a teleport, measures zero (renderer.md:8889), so it would draw no blur.

**What turning it on brings.** All of it is behind `renderer.reconstruction.inputs`, off by default (renderer.md:8859; `settings.h`:513). The same switch **moves the picture by an eight-phase sub-pixel offset** and keeps last frame's visibility buffer. With no accumulation to average the phases, the picture is drawn at a different offset each frame, up to 0.44 px from the pixel's centre along an axis and never at it (`sample_offset`, `systems/renderer/src/view_set.cpp`:346), so **a still wall shifts from frame to frame with nothing moving**. The motion has the offset taken out, so a blur would neither see that shift nor hide it.

For a pass at native resolution the offset must therefore not come along with the motion. No setting separates them today: whenever the motion pass exists the frame takes its phase's offset (`systems/renderer/src/scene_renderer.cpp`:4163), and `renderer.reconstruction.phases` is read only under the accumulation (`systems/renderer/src/settings.cpp`:1453). The motion pass itself does not need one: its block holds the offset as a number, zero for none (motion.h:84). A cost or a picture taken with the switch as it stands is of the offset picture. Roadmap R502 is the row for the motion without the offset, and a blur needs it first.

**Its cost, measured earlier** (renderer.md:9076; RTX 5090, 3840 × 2160, traced, bounce on, the processor shared): `gpu_ms.motion` 0.067 ms at the median on the desert overlook, 0.088 to 0.095 on the grove. Memory at that size: 33 MB for the motion and 66 MB for last frame's visibility, and the pool's bytes again. A frame with the inputs on and no provider still counts as native, and names the motion's share (renderer.md:8839).

**Where a pass would sit** ([frame passes](../subsystems/renderer.md#frame-passes), frame_pass.h).

- The stages are `AfterResolve`, `Exposure`, `Reconstruction`, `Finished`, in that order (frame_pass.h). The plan's order is exposure, bloom, depth of field, motion blur, then the upscale ([04 §4.2](../plan/04-renderer.md#42-frame-architecture), step 8). `Finished` lies after the reconstruction; R473 added it, for the glare.
- **A renderer holds eight frame passes** (`k_max_frame_passes`, frame_pass.h; four until W407, 2026-12-25). Its own exposure, white balance, texture feedback, glare (R473) and accumulation each take one when on (`systems/renderer/src/scene_renderer.cpp`:1744, 1757, 1768, 1819), and a host's medium, its collision view and its rain are three more, so a frame with all eight has no place left and a pass for the blur grows the table.
- With any pass registered the resolve writes linear, exposed radiance in half floats and one encode draws it to the target, so a blur there averages light and not display codes. That image is 8 bytes a pixel, 66 MB at 3840 × 2160 (derived). A pass may hand on an image of its own through `FramePassReport::color`. With none registered the frame is byte for byte what it was (renderer.md:5666).
- The overlay is composited after those passes, so an interface drawn through it would not blur.
- A pass reads depth from the visibility buffer's high 32 bits, reversed, zero where nothing was drawn. A pixel the stand-in sky left clear has alpha 0 (renderer.md:5662).
- A view may be a Panini view, resampled from a wider source (`FramePassView::panini`, frame_pass.h:85). The motion is in the **source's** pixels there.
- The medium is drawn into the picture before a later pass sees it, so fog over a moving thing carries the thing's motion.

**The reference** ([renderer](../subsystems/renderer.md#reference-renderer), `reference.h`). One ordinary frame, then N dispatches of a path tracer against that frame's structures. It takes one camera and one pair of clocks (`world_time_s`, `sky_time_s`, reference.h:78); no ray carries a time, so it draws **no motion blur today**. It gives back a linear buffer, and a pixel's Nth sample depends on the pixel, N and a seed alone, so method E is an average of its linear pictures at several moments, each with a seed of its own: under one seed every moment repeats the same samples and their noise does not average away. The caller has to set the camera, the clocks, the moved instances and the poses at each. Its default is 64 samples (reference.h:52); its noise floor by sample count is in the table at renderer.md:6088.

**The two shutters the engine draws**: the sand's ripples in time-lapse, whose travel in a frame counts as footprint, whole at a quarter of a wavelength a frame and gone at a half (renderer.md:7004); and, since W407 (2026-12-25), the rain, whose every drop is drawn as its fall over an exposure the scene states, 1/60 s by default and never the frame's own time ([precipitation](../subsystems/precipitation.md#the-rain)).

**The measurement rule**: a cost is native, reconstruction off ([ADR-0064](../adr/0064-every-measurement-is-native.md)).

## 7. What is not known

**The figures to lean on**, gathered:

1. **180°**: half the frame's motion; 1/120 s at 60 fps.
2. **1.2 px** of smear is about where a careful eye sees it, and **6 px** about where softness is objected to, at about 1.5 picture heights from a 2160-row picture, the distance being this page's reading of the test (3.2).
3. **5 to 10 px a frame** is where stepping may begin to show; at 60 fps that is 300 to 600 px/s, and a 90° a second turn is 3,000.
4. A display lit for the whole frame already smears what the eye follows by the frame's whole motion; a 180° blur adds 12 % to that smear's standard deviation, and half again to its length from end to end.
5. **3.77 ms** at 1920 × 1080 and 35 reads, on a GTX 780 in a paper of 2014, is the one cost read for a filter that handles crossing motions. **It is not a cost at 3840 × 2160 on today's hardware and pins nothing**; it says how the cost grows, with the reads and with the pixels.

**What this page could not answer.**

- What viewers prefer at 60 and 120 fps on a 3840 × 2160 display. The preference read is at 30 fps and 640 × 360; the judder study found no effect of the angle, at slow pans only. The frame-rate and shutter studies that would answer it could not be opened.
- Whether blur along the motion eases or worsens discomfort. The one study read used another kind of blur and was not significant.
- What any filter costs on current hardware at this resolution.
- How a shadow's or a reflection's own motion can be had for a blur. A 2021 paper follows their causes for a denoiser; only its abstract was read.
- What a curved-path filter gains: about 4 ms at 1920 × 1080 is claimed in a search excerpt alone, which pins nothing.
- A cinema camera's readout time, and a real shutter's opening curve.
- How dense, thin, swaying leaves fare: every published case read is a pole, a wheel or a figure. The row looks at leaves, and nothing here predicts them.
- A surround of 11520 × 2160 puts its sides far from the centre of vision, where the eye's window is smaller (W12) and a turn moves fastest. No source read says how much softness passes there.

**What a second reading should look for**: the four papers over the size limit, first the 2012 filter and the 2022 traced one with a denoiser; the two broadcast studies of shutter against frame rate; a 2020 user study of a synthetic shutter's effect on judder (SMPTE Motion Imaging Journal 129/1, known from a listing alone); and Burr and Morgan's thresholds for a moving edge, which would say how much smear an eye forgives while a thing is moving.
