# Depth of field from a lens: the blur circle, what a viewer sees of it, and the ways to draw it

Roadmap R475, 2026-12-24. Read and derived, nothing built and nothing measured here. This is the row's first step: what a lens does, in numbers a camera record and a pass can be written from. The row stays open.

Words used throughout. The **blur circle** (the circle of confusion) is the patch of the sensor that one point of the scene lights when it is out of focus. The **pupil** is the lens's opening as seen from the scene. A **highlight** is a small thing much brighter than what is round it, whose blur circle is therefore seen as a shape.

## 1. What the row needs answered

1. How wide is the blur circle, from focal length, f-number, focus distance and sensor size, and what is it in pixels at 3840×2160?
2. Where does that formula stop being true?
3. Below what circle may a pass leave a pixel alone?
4. What does a real lens do that an even disc does not, and by how much?
5. Which published ways draw it from a frame's colour and depth, what do they cost, and where does each fail?
6. What does a traced reference do instead, and how many samples does it need?
7. What does this engine's frame already hold for it?

## 2. The sources

Opened and read:

| Source | Host | Read how | Terms as read | What is taken |
|---|---|---|---|---|
| H. H. Nasse, "Depth of Field and Bokeh", a lens maker's camera lens division, March 2010, 45 pages | lenspire.zeiss.com | the saved PDF as text, whole; its photographs and drawn curves not looked at | none stated in the text | the optics, the criteria, two macro lenses' tables, the pupil's shape, the rim, the colour of the rim |
| A. B. Watson, A. J. Ahumada, "Blur clarified: a review and synthesis of blur discrimination", Journal of Vision 11(5), 2011, the authors' copy | ntrs.nasa.gov, served from its own storage | the saved PDF as text: pp. 3-10, 17-18, 24-25 | © 2011 ARVO | how little blur is seen |
| M. Ashraf, A. Chapiro, R. K. Mantiuk, "Resolution limit of the eye: how many pixels can we see?", arXiv 2410.06068, 2024 | arxiv.org | the HTML text, through a fetch tool's answers | CC BY 4.0 | the finest pattern seen |
| ITU-R Recommendation BT.2100-3, February 2025 | itu.int | the saved PDF as text: the viewing-environment table and its notes | © ITU 2025, all rights reserved | the viewing distance |
| Four lenses' specification pages of their maker's museum (100 mm f/2.8 macro, 85 mm f/1.4, 50 mm f/1.8, 50 mm f/1.4) | global.canon | each page, through a fetch tool's answers | © Canon Inc. | blades, closest focus, greatest magnification |
| A full-frame camera's specification page, 2026 | helpguide.sony.net | the page, through a fetch tool's answers | © Sony Corporation | a sensor's size |
| A Super 35 digital cinema camera's format page, 2024 | docs.red.com | the page, through a fetch tool's answers | © RED.COM, all rights reserved | a sensor's size |
| A lens test's vignetting page, one 50 mm f/1.4 for full frame | lenstip.com | the page, through a fetch tool's answers | © CO-NET Robert Olech, no redistribution | corner light against f-number |
| J. Demers, "Depth of field: a survey of techniques", GPU Gems, ch. 23, 2004 | developer.nvidia.com | the chapter, through a fetch tool's answers | © 2004 NVIDIA Corporation | the families of method, their failures |
| E. Hammon, "Practical post-process depth of field", GPU Gems 3, ch. 28, 2007 | developer.nvidia.com | the chapter, through a fetch tool's answers | none seen in the answer | the blurred-foreground form, its cost |
| M. Kraus, M. Strengert, "Depth-of-field rendering by pyramidal image processing", Computer Graphics Forum 26(3), 2007 | cs.cit.tum.de (authors' institution) | the saved PDF as text: abstract, sections 1 and 2.1-2.2, and the key passages of 2.3-5 found by search, not every line | © The Eurographics Association and Blackwell Publishing 2007 | the lens ray, blurred slices with filled holes, timings |
| D. C. Schedl, M. Wimmer, "A layered depth-of-field method for solving partial occlusion", 2012 | cg.tuwien.ac.at (authors' institution) | the saved PDF as text, whole | copying without fee for personal or classroom use, else by permission | peeled layers, the timings of three methods |
| K. Garcia, "Circular separable convolution depth of field", SIGGRAPH 2017 Talks, 2 pages | history.siggraph.org | the saved PDF as text, whole | © 2017 the author, the usual ACM notice | a disc blur in two passes |
| Y. W. Tan, N. Chua, N. Biette, A. Bhojan, "A hybrid system for real-time rendering of depth of field effect in games", arXiv 2210.06158, 2022 | scitepress.org (the publisher, GRAPP 2022) and arxiv.org | the publisher's PDF, through a fetch tool's answers, for every figure taken here; the preprint's saved PDF as text, whole | © 2022 SCITEPRESS, all rights reserved; the preprint CC BY 4.0 | the half-size gather's sizes, rays at silhouettes, timings |

Not read. **None of these pins anything here**:

| Source | What answered |
|---|---|
| C. Kolb, D. Mitchell, P. Hanrahan, "A realistic camera model for computer graphics", SIGGRAPH 1995 | the authors' page opened, the abstract only; the paper is a PostScript file and was not opened |
| R. L. Cook, T. Porter, L. Carpenter, "Distributed ray tracing", SIGGRAPH 1984 | the first page redirects to a site index that does not list it; known here through Kraus and Strengert, who restate its lens |
| S. Lee, E. Eisemann, H.-P. Seidel, "Real-time lens blur effects and focus control", ACM TOG 29(4), 2010 | three timeouts; its timings here are Schedl and Wimmer's run of their own version of it |
| L. Franke, N. Hofmann, M. Stamminger, K. Selgrad, "Multi-layer depth of field rendering with tiled splatting", PACMCGIT 1(1), 2018 | a bot check |
| K. Selgrad, L. Franke, M. Stamminger, a poster on tiled splatting, Eurographics 2016 | refused (403). The next paper's search record named the same library, so it was not asked again |
| L. McIntosh, B. E. Riecke, S. DiPaola, "Efficiently simulating the bokeh of polygonal apertures in a post-process depth of field shader", Computer Graphics Forum 31(6), 2012 | a search excerpt only: square, hexagonal and octagonal openings by separable filters |
| Y. Sheng and others, an occlusion-aware lens blur, arXiv 2308.08843, 2023 | too large for the fetch tool |
| T. Kosloff, a thesis on fast filters for depth of field, 2010 | too large for the fetch tool |
| T. Friedrich and others, a 2016 paper on lens blur | the connection was refused |
| M. El Helou, F. Dümbgen, S. Süsstrunk, "AAM: an assessment metric of axial chromatic aberration", ICIP 2018 | the paper refused (429); the laboratory's page opened and gives no figure |
| Two 85 mm f/1.4 data sheets and one 50 mm f/1.4 sheet of a lens maker | not found (404) at three regional hosts |
| J. Jimenez, 2014, and G. Abadie, 2018, course talks on real-time rendering, SIGGRAPH | only slide files of 426 MB and 150 MB are offered; known here through Tan and others |

## 3. What was found

### 3.1 The blur circle

Symbols, all lengths in metres unless said: `f` focal length; `N` f-number; `A = f / N` pupil diameter; `s` focus distance; `d` the point's distance, both measured from the lens **along the view axis**; `m = f / (s - f)` magnification at the focus; `c` the blur circle's diameter on the sensor; `w`, `h` the sensor's width and height; `W`, `H` the picture's in pixels.

- **The circle**: `c = A · m · |1 - s/d|`. This is the thin-lens circle that Demers, Kraus and Strengert, and Schedl and Wimmer each print in their own form, rearranged here; the last two credit it to Potmesil and Chakravarty (1981, and the journal version of 1982).
- **The largest a background can reach**: `c_far = A · m`, as `d` goes to infinity. In front of the focus there is no limit: at `d = s/2` the circle is already `c_far`, and at `s/5` four times it. Nasse's calculated chart shows the same: with an 85 mm focused at 1.8 m the blur hardly grows once the background is about 10 m behind the subject (p. 26).
- **In pixels**: `c_px = c · W / w`.

Two forms follow (derived here) that a pass will want:

- **From the angle of view alone.** The image distance is `v = f·s/(s - f)`, so `m = v/s`, and `cot(fov/2) = 2v/h`. Then `c_px = A · K · |1/s - 1/d|` with `K = cot(fov_y/2) · H/2`. Once the drawn angle of view is known, **the pupil's diameter in metres and the focus distance are the whole of the optics**; the sensor and the focal length only set the angle.
- **From the stored depth.** The engine keeps `z = near / d` (section 6), so `c_px = c_far_px · |1 - s·z/near|`: **linear in the depth word**, one multiply and one add, with the sign telling front from back. Demers notes the same of an ordinary depth buffer. The sky's zero gives `c_far` with no special case.

Worked values, 3840 pixels across the sensor's width, 16:9 cropped from the width, thin lens. "Full frame" is 35.9 mm wide (9.35 µm a pixel); "S35" is 24.58 mm wide (6.40 µm a pixel, the Super 35 camera's 16:9 mode). The pairs of lens and format are examples.

| Lens, format, focus | Vertical view | Pupil | Infinity | Point at half the focus distance | At 0.8 of it | At 1.25 | At twice | Circle under 1 px from ... to |
|---|---|---|---|---|---|---|---|---|
| 50 mm f/1.8, full frame, 2 m | 22.3° | 27.8 mm | 0.712 mm, 76 px | 76 px | 19 px | 15 px | 38 px | 1.974 to 2.027 m |
| 50 mm f/1.8, S35, 2 m | 15.4° | 27.8 mm | 0.712 mm, 111 px | 111 px | 28 px | 22 px | 56 px | 1.982 to 2.018 m |
| 50 mm f/5.6, full frame, 2 m | 22.3° | 8.9 mm | 0.229 mm, 24 px | 24 px | 6.1 px | 4.9 px | 12 px | 1.922 to 2.085 m |
| 50 mm f/8, full frame, 5 m | 22.6° | 6.2 mm | 0.063 mm, 6.8 px | 6.8 px | 1.7 px | 1.4 px | 3.4 px | 4.36 to 5.87 m |
| 85 mm f/1.4, full frame, 2 m | 13.0° | 60.7 mm | 2.69 mm, 288 px | 288 px | 72 px | 58 px | 144 px | 1.993 to 2.007 m |
| 85 mm f/1.4, full frame, 1.8 m | 12.9° | 60.7 mm | 3.01 mm, 322 px | 322 px | 80 px | 64 px | 161 px | 1.794 to 1.806 m |
| 19.4 mm f/2.8, full frame, 5 m | 54.8° | 6.9 mm | 0.027 mm, 2.9 px | 2.9 px | 0.7 px | 0.6 px | 1.4 px | 3.71 to 7.65 m |

- The limits in the last column are `s / (1 ± e)` with `e = c/c_far`, so the focus distance is the harmonic mean of the two, as Nasse states (p. 15). Where `e` reaches 1 the far limit is infinity.
- **The engine's default 55° view is a 19.4 mm lens on full frame, 13.3 mm on S35.** At f/2.8 focused at 5 m such a lens blurs nothing by more than 3 pixels unless it stands nearer than half the focus distance. A blurred background needs a long lens, a near focus or an unreal aperture.
- **The same picture from two formats** needs f-numbers in the ratio of the formats (Nasse, pp. 9-10). The table's first two rows are not that case: they are one lens on two sensors.

### 3.2 Where the thin lens stops being true

| What | Figure | Source |
|---|---|---|
| The engraved f-number near the subject: light lost, and the widest opening that is left, for two f/2 macro lenses | at 1:100, 0.1 EV both; at 1:10, 0.4 EV (50 mm) and 0.5 EV (100 mm); at 1:2, 1.4 and 1.7 EV, so f/3.2 and f/3.6 | Nasse, pp. 17-18 |
| The same from the thin lens, `2·log2(1 + m)` | 0.28 EV at 1:10; 1.17 EV at 1:2 | derived here |
| The focal length while focusing | "changes with the focusing" in macro lenses whose groups move; **no figure given** | Nasse, p. 16 |
| Diffraction: the smallest spot's diameter | about the f-number in micrometres | Nasse, p. 17 |

- `c = A·m·|1 - s/d|` already carries the thin lens's light loss, because it uses the true image distance. What it misses is a real lens's further loss: 0.1 to 0.5 EV at 1:10 to 1:2 in these two.
- **Breathing, inferred.** A thin lens at magnification `m` needs `f = L / (2 + m + 1/m)` for a subject at `L` from the sensor. From the maker's closest focus and greatest magnification, taking the stated distance as from the sensor (the usual convention, not stated on the pages) and ignoring the lens's own thickness:

| Lens | Closest focus | Greatest magnification | Equivalent thin lens there |
|---|---|---|---|
| 100 mm f/2.8 macro | 0.30 m | 1.0 | 75 mm |
| 85 mm f/1.4 | 0.85 m | 0.12 | 81 mm |
| 50 mm f/1.4 | 0.45 m | 0.15 | 51 mm |
| 50 mm f/1.8 | 0.35 m | 0.21 | 50 mm |

  So three ordinary lenses are thin to within about 5% at their closest focus, and a macro lens is not: a true 100 mm thin lens cannot reach life size nearer than 0.40 m. This is an indication and not a measurement of any lens.
- In the thin lens the view narrows as the focus nears, by `1 + m`: 1.03 for the 50 mm at 2 m, 1.04 for the 85 mm. A real lens may narrow, hold or widen; no source read gives a figure.
- Diffraction on full frame at this pixel size reaches one pixel at about f/9 and on S35 at about f/6 (derived). It is no part of the depth's blur: it is the same everywhere in the picture.

### 3.3 What a viewer can see of it

A pixel at 2160 rows, from the picture height `P` (derived; BT.2100-3 gives 1.6 to 3.2 heights for 3840×2160, the lower where resolution is judged):

| Distance | One pixel | Pixels a degree |
|---|---|---|
| 1.6 P | 0.99 arcmin | 60 |
| 2.4 P | 0.66 arcmin | 90 |
| 3.2 P | 0.50 arcmin | 121 |

What is seen:

| Finding | Figure | Source |
|---|---|---|
| The least blur told from a sharp edge, as a Gaussian's standard deviation | about 0.4 to 1 arcmin over the studies fitted together: 0.4 the lowest, 0.6 another, 0.516 at contrast 0.2, near 1 in three | Watson and Ahumada |
| One early study | a half to a fifth of the others'; the authors set it aside as the exception | the same |
| The least **difference** told between two blurs | smallest near a blur of 1 arcmin, then rising with the blur; about 0.15 arcmin there in the most sensitive study kept, and over all of them down to about half the least blur seen | the same |
| The finest black-and-white pattern | 94 pixels a degree at the fovea (the median of 18 observers, at 100 cd/m²; 95% of them from 77 to 117); 40 at 10° out, 21 at 20° | Ashraf and others |
| The photographer's criterion | diagonal/1500, 2 arcmin as viewed; diagonal/3000, 1 arcmin, the strictest worth using | Nasse, p. 19 |
| The blur that parts a subject from its background | circles over about 1/100 of the diagonal | Nasse, p. 26 |

An even disc of diameter `c` has a standard deviation of `c/4` along any line through it (derived), so 0.4 to 1 arcmin is a disc of **1.6 to 4 arcmin**, which agrees with the photographer's 1 to 2 arcmin at the strict end:

| | At 1.6 P | At 3.2 P |
|---|---|---|
| Disc at the lowest threshold (0.4 arcmin) | 1.6 px | 3.2 px |
| Disc at 0.516 arcmin | 2.1 px | 4.2 px |
| Disc at 1 arcmin | 4.0 px | 8.0 px |
| Diagonal/3000 and diagonal/1500, of the 16:9 picture | 1.5 and 2.9 px at any distance | |
| 1/100 of the same diagonal | about 44 px at any distance | |

- **A circle of 1 pixel or less is under every threshold but the exceptional study's at the nearest distance the recommendation gives.** A pass may leave such a pixel as it was. Tan and others treat a circle under √2 pixels, a pixel's own diagonal, as in focus; at 1.6 P that too is under the lowest threshold, 1.6 px.
- Two cautions. The thresholds are for edges of ordinary contrast, by few observers; a highlight many times brighter than its surroundings is spread visibly by a circle that hides on an edge. And the least difference is finer than the least blur, so a **step** in blur between neighbouring pixels (between two slices, or at the skip's edge) is seen sooner than the blur itself: the most sensitive study's 0.15 arcmin of deviation is a disc change of 0.6 arcmin, or 0.6 px at 1.6 P. That study compared two separate edges, each of one blur; no source read measured a step inside one edge.

### 3.4 What a real lens does that an even disc does not

| Effect | What is known | Figure | Source |
|---|---|---|---|
| **The blades** | the shape is the opening's own, upside down between front and back; half a stop down, short arcs of the full circle remain between the straight sides; more blades, curved, come near a circle | blades: 7, 8, 9 and 9 in the four lenses above, three of them stated as circular; Nasse shows 5, 6, 8, 9 | Nasse, pp. 31, 34; the maker's pages |
| **When the shape is seen** | only for a thing much smaller than its blur circle; lines, edges and large things do not show it; many overlapping circles hide it | none given; "a size ratio" | Nasse, pp. 31-34 |
| **The bright rim** | rays through the lens's margin cross early (spherical aberration). Under-corrected: a bright ring in front of the focus, a soft fall behind it. Over-corrected: the reverse | in the calculated charts, within about -1 to 0 EV of the even disc with mild correction; up to about +4 EV at the rim with a stronger counter-correction (**read from the axes' ends, not from the curves**) | Nasse, pp. 36-39 |
| | it fades as the blur grows, and with one stop closed; colours blur the peak in a real lens | one stop | Nasse, pp. 39-40 |
| **The cat's eye** | the barrel cuts the slanted cone toward the frame's edge: the disc becomes the overlap of circles; a polygon a mixed shape; gone when stopped down | see below | Nasse, p. 31 |
| **Colour along the axis** | each wavelength focuses at its own depth: behind the focus a purple core and a green rim, in front the reverse; it fades with strong blur and with stopping down | the focus moves by the order of 0.1 mm between 400 and 700 nm, "similar" to the spherical error (**the chart's axis**, which runs from -0.04 to 0.1 mm; the curve was not looked at; one example) | Nasse, pp. 39-40 |

- **The polygon's area** (geometry): an opening of `n` straight blades fills `(n/2π)·sin(2π/n)` of its circle: 0.76, 0.83, 0.87, 0.90, 0.92 for 5 to 9. An f-number is an amount of light, so a polygon that keeps it is larger across its corners than the disc by the inverse square root: 1.15 for five blades, 1.04 for nine.
- **The cat's eye, one lens** (a 50 mm f/1.4, uncorrected raw files, the frame's corner): the light is down 2.16 EV at f/1.4, 1.59 at f/2, 0.97 at f/2.8, 0.48 at f/4 and 0.23 at f/5.6. The page's percentages (52% at f/1.4) are not the same quantity: 2.16 EV is 78% of the light, and the two agree only if the percentages are of the file's encoded values. The EV figures are used. If what is left at f/5.6 is the natural fall-off and the rest is the barrel's cut, and the cut is by a circle as wide as the pupil, then the corner's disc has the following shape (**inferred**, one lens):

| f-number | Pupil area left in the corner | Short axis, of the full disc | Long axis |
|---|---|---|---|
| 1.4 | 0.26 | 0.38 | 0.78 |
| 2 | 0.39 | 0.50 | 0.87 |
| 2.8 | 0.60 | 0.68 | 0.95 |
| 4 | 0.84 | 0.87 | 0.99 |

- **How far a colour shift matters** (derived): a focus error `e` along the axis changes the circle by `e/N`. At f/1.4, 0.1 mm is 0.07 mm, 7.6 px on full frame: large beside a 20 px circle, nothing beside a 288 px one. That is the published fading with blur, in pixels. At f/8 it is 1.3 px.

## 4. The ways to draw it

### 4.1 Compared

Published costs are on the cards and picture sizes stated; **none is at 3840×2160, and none is scaled here**.

| Method | Takes | Cost as published | Right about | Wrong about |
|---|---|---|---|---|
| **Rays through the lens** (Cook and others 1984, as Kraus and Strengert restate it) | the scene | rays times pixels; section 4.3 | everything the thin lens is: what lies behind a blurred edge, highlights, overlap | noise, slowest at small bright things |
| **Many whole pictures from points on the lens, averaged** (Haeberli and Akeley 1990, in Demers and in Schedl and Wimmer) | the scene, drawn again each time | about one picture for each 4 pixels of the largest circle's area, so about 50 for a radius of 8 px (Demers); 256 pictures at 1024² took 4,163 and 4,809 ms on a GTX 480 (Schedl and Wimmer) | the same | copies of edges show when too few; shading repeated |
| **Rays through peeled depth layers** (Lee and others 2010, in Schedl and Wimmer's own version) | several depth layers | at 1024² on a GTX 480: 1,348 to 1,443 ms at 256 rays, 188 to 211 ms at 32 | hidden things, as far as the layers hold them | noise at few rays; closed meshes and back faces needed |
| **Peeled layers, each blurred, blended** (Schedl and Wimmer 2012) | four peeled pictures, 17 to 22 depth slices | 98 to 102 ms at 1024² on a GTX 480, of which 40 to 46 the peeling | a sharp thing seen through a blurred one | the blur is Gaussian, so no highlight has a shape; surfaces seen edge-on across slices can still show steps |
| **Slices of one picture, holes filled, blurred** (Kraus and Strengert 2007) | colour and depth | at 1024² on a GeForce 7900 GTX: 34.5 ms with 6 slices, 70.4 ms with 12 | few leaks, no dark outlines | what is behind is invented from its neighbours; Gaussian; smoothed depth edges make faults, so it wants depth that is **not** antialiased |
| **Every pixel drawn as its disc** (splatting; Demers, Kraus and Strengert) | colour and depth, sorted | millions of discs; no time read | a highlight keeps its shape and its light, by construction | needs order; nothing known behind an edge |
| **A gather at half size, front and back apart** (Jimenez 2014, as Tan and others built it) | colour, depth, the largest circle in each tile | a 9-read prefilter, 49 reads in 3 rings (Tan and others use 81), a 3×3 median, then up; 1.42 to 1.69 ms with the 81 on an RTX 2080 Ti, the picture's size not stated | cheap, bounded | a blurred front grows outward over its background, which is not uncovered but guessed; thin shapes thicken; sparse reads make noise on highlights |
| **The front's circle blurred, then a variable blur** (Hammon 2007) | colour, depth, a quarter-size circle map | about 9.6 reads a pixel; 1 to 1.5 ms at 1024×768 on 2006's cards | soft front edges with no line | not a lens: a sharp front bleeds onto a blurred back (of such methods' faults the one Demers finds least objectionable); a haze round near things; no highlight shape |
| **A disc in two passes with complex weights** (Garcia 2017) | colour and circle size | reads grow with the radius, not its square; one component for the front, two for the back; **no time printed** | large, flat, round discs | round only; banding with one component; needs care with precision; one radius a filter, so the size's changes are approximate |
| **The gather, with rays where a front silhouette is** (Tan and others 2022) | the above, and the scene | 0.04 and 0.07 ms for each further ray a pixel allowed in two shots, at half size; the whole 2.19 to 6.26 ms on an RTX 2080 Ti | a true view past a blurred edge | as published it leans on **accumulation over frames**, which no cost or picture here may count on (section 6): ghosts, and noise at 1 ray |

### 4.2 The three cases

- **Sharp in front of blurred.** The sharp thing's colour must not spread into the background's blur. Every method handles it with depth: a read counts only if its own circle reaches the pixel. Demers' simplest gather and Hammon's do not, and glow.
- **Blurred in front of sharp.** The hard one, and the row's leaves and branch. Two things are needed and the frame has one of them. The front must spread **outward** past its silhouette, so a pixel has to learn of a neighbour's circle larger than its own (the tiles' largest circle). And **inside** the silhouette, for half a circle's width, the background shows through, and the picture does not hold it. A gather keeps the front opaque there or invents what is behind; slices fill from the neighbours; only layers or rays know.
  - What right looks like (derived): a strip `b` pixels wide, much thinner than its circle `c`, covers at most `4b/(πc)` of the light at its middle. A 4-pixel branch under a 20-pixel circle is a quarter opaque **at its darkest**, and what stands behind it shows at three quarters. A pass that keeps the branch solid is wrong by a factor of four, not by a shade.
- **Highlights.** A blur is energy-true only in linear light, before the display's curve. A small highlight of `k` pixels keeps `k/(πc²/4)` of its brightness: 1/314 at 20 px, 1/65,000 at 288. A sparse gather meets it or misses it: 49 reads at half size over a 288-pixel disc is one read for each 330 half-size pixels, so the prefilter (which spreads each pixel to about the reads' spacing) decides the look. Splatting only the few brightest pixels is the other published way; its cost was not read from a source that prints one.

### 4.3 What a traced reference does

- **The rule** (Kraus and Strengert, section 2.1, after Cook and others). Take the pixel's ordinary ray through the lens's centre to where it meets the plane of focus; choose a point on the pupil's disc, of radius `A/2`; trace from that point through that place. The plane is at an **axial** distance `s`, not at a distance along the ray. Everything in 3.1 follows from it with no formula for the circle, so it is a true check of the pass's circle. A polygon, a cut pupil or a bright rim is a change of where the points are chosen or how they are weighed.
- **Its noise on a highlight** (derived). A one-pixel highlight spread over `D = πc²/4` pixels is hit by one lens ray in `D`, so with `n` samples the relative error is about `sqrt(D/n)`:

| Circle | Pixels in it | Error at 1,024 samples | Samples for 5% |
|---|---|---|---|
| 8 px | 50 | 22% | 20,000 |
| 20 px | 314 | 55% | 126,000 |
| 64 px | 3,217 | 177% | 1.3 million |
| 288 px | 65,144 | 800% | 26 million |

  A highlight of `k` pixels divides the last column by `k`. So a picture at the corpus's sample count is a good reference for blurred **surfaces** and a useless one for small highlights; those are checked against the formula, by a source several pixels wide, or by averaging the total light in the disc rather than each pixel.

## 5. What the engine should take

| Name | Value | Range | Unit | From |
|---|---|---|---|---|
| blur circle | `A · K · abs(1/s - 1/d)` | 0 up; no limit in front | px | 3.1 |
| the same from the depth word | `c_far_px · (1 - s·z/near)`, the sign kept | | px | 3.1 |
| pupil diameter | `f / N` | 6 to 61 mm in the table | m | 3.1 |
| sensor, full frame | 35.9 × 23.9 | | mm | the camera's page |
| sensor, Super 35 at 16:9 | 24.58 × 13.82 | | mm | the camera's page |
| circle a pass may leave alone | 1 | up to 1.6, the lowest threshold at 1.6 P | px | 3.3 |
| step in blur that must not show | 0.6 | the most sensitive study's | px of disc at 1.6 P | 3.3 |
| circle that parts a subject from its background | 1/100 of the diagonal, 44 px | | | Nasse, p. 26 |
| blades | 7 to 9, curved | 5 to 9 | | 3.4 |
| polygon's width for the same light | 1.15 to 1.04 times the disc's | 5 to 9 blades | | 3.4, geometry |
| corner disc's short axis | 0.38 at f/1.4, 0.87 at f/4 | one lens | of the disc | 3.4, inferred |
| axial colour | of the order of 0.1 | one example's axis, its curve unread | mm of focus | 3.4 |
| branch's opacity | `4b/(πc)` at the middle, for `b` much under `c` | | | 4.2, for the row's closing test |

No figure exists for these, and none is proposed: the rim's strength as a default (the source gives charts of unnamed corrections), how a common lens's view changes with focus, the circle at which a highlight needs its shape, and how much brighter than its surroundings a highlight must be to be treated apart.

What only a measurement can choose, taken as the row says: native 3840×2160, traced primaries and shadows, the bounce on, reconstruction and accumulation off.

- **Reads against noise.** With no accumulation, whatever noise the gather leaves is in the picture. Measure 49 against 81 reads, each with its prefilter, at circles of 20, 76 and 288 px.
- **Guessed background against rays past the silhouette.** The rays answer the row's hard case truly and cost by the blurred front's area. The published version is not evidence here, because its few rays are cleaned over frames. Measure the rays a pixel that look clean alone.
- **The largest circle drawn.** A clamp bounds the tiles' search and the gather's spacing. The table says what a clamp loses: on full frame 100 px holds a 50 mm f/1.8 at 2 m and not an 85 mm f/1.4.
- **Half size against full.** A half-size gather cannot hold a circle near 1 or 2 px, so the join to the sharp picture lies where the eye is most sensitive to a step.
- **1 px against 1.6 px for the skip**, by the picture difference from a traced lens.

## 6. What the engine already has

Read at `55eb8adda`. Facts, no design.

- **The camera** is a position, a target, a vertical view of 55°, a near distance of 0.1 m and a roll (`systems/renderer/include/systems/renderer/view_set.h:43-51`). It has **no focal length, sensor, aperture, focus distance, shutter or sensitivity**, and neither have the protocol's `RenderCamera` (`schemas/protocol.schema:1008-1017`), a camera path's `CameraKey` (`schemas/scene.schema:2617-2631`) or the path's key in memory (`systems/renderer/include/systems/renderer/camera_path.h:31-36`). It is a pinhole.
- **`K` of section 3.1 exists**: a view's `proj_scale` is `cot(fov_y/2)` times half the source's height (`view_set.h:216-219`), kept for the detail choice.
- **Depth for each pixel exists in every shaded frame of a path with a visibility buffer** (every path but the direct one): the high 32 bits of the visibility buffer's 64-bit word, a reversed-Z float, 0 where nothing was drawn (`systems/renderer/include/systems/renderer/frame_pass.h:77-81`, `:150-153`). The projection has no far plane (`core/math/include/core/math/math.h:586-601`), so the word is `near / d` with `d` in metres along the view axis: the form 3.1 asks for. It is one sample a pixel and not antialiased. A Panini view's region is wider than its rectangle and resampled (`frame_pass.h:85`), so the two do not match pixel for pixel there.
- **What that depth does not know.** It is the nearest drawn surface's. A pane that is seen through (`renderer.glass.through`, off by default) is a surface of the resolve, whose ray goes on behind it ([glass seen through](../subsystems/renderer.md#glass-seen-through)), so the word holds the pane and the colour holds the room; the same is so of a mirror. A medium is composited on the colour and writes no depth ([frame passes](../subsystems/renderer.md#frame-passes)).
- **Motion for each pixel** exists only with `renderer.reconstruction.inputs` on, which is off by default: two half floats, in pixels since the last frame, x right and y down (`domain/gfx/include/domain/gfx/motion.h:10-24`, `frame_pass.h:154-161`). A lens's blur of one frame does not need it.
- **Where such a pass would sit.** A frame pass is handed the picture as linear exposed light in `R16G16B16A16Sfloat`, before the display's curve, and the depth, and may hand on another image in its place (`frame_pass.h:67`, `:104-110`, `:135-153`). There are four stages, `AfterResolve`, `Exposure`, `Reconstruction` and `Finished`, the last **after the reconstruction**, where the glare (R473) is drawn (`frame_pass.h`). At most eight passes are held (`k_max_frame_passes`; four until W407, 2026-12-25), and the renderer itself registers up to five: the exposure, the white balance, the texture feedback, the glare (R473) and the accumulation or a named provider in its place (`systems/renderer/src/scene_renderer.cpp:1744`, `:1757`, `:1768`, `:1819`; `systems/renderer/src/reconstruction_pass.cpp:27`), beside a medium's (`systems/volumetrics/src/volumetrics.cpp:802`), the collision view's (`systems/scene_collision/src/collision_draw.cpp:425`) and, since W407, the rain's (`systems/precipitation/src/precipitation.cpp`), so a frame with all eight has no place left and a lens's pass grows the table ([frame passes](../subsystems/renderer.md#frame-passes)). A pass runs only in a shaded frame of a path with a visibility buffer.
- **The curve, the transfer and the dither come after every frame pass**, in one encode (`scene_renderer.cpp:8190-8211`), so a pass at any stage works in linear light. The linear picture is 8 bytes a pixel, 66 MB at 3840×2160; a half-size layer of the same format would be 16.6 MB.
- **The plan** names the effect in one word, before the reconstruction ([plan 04 §4.2](../plan/04-renderer.md#42-frame-architecture), step 8). The row says that if it runs after, it needs the stage R473 adds.
- **The exposure is metered from light and not from a camera** ([exposure](../subsystems/renderer.md#exposure)): `EV100 = log2(E/2.5)`, so an aperture stated today would change the blur and not the brightness.
- **The reference path tracer** starts every primary ray at the eye, with a jitter over the pixel (`domain/gfx/shaders/path_trace.slang:603-616`): the pinhole, with no lens. It already draws a random pair for each sample. It draws one view and needs cluster acceleration structures. The corpus runs at 1,024 samples, 0.04 to 0.05 s for two small scenes at 640×480 ([reference renderer](../subsystems/renderer.md#reference-renderer)).
- **Native only.** Every cost and every judged picture is at the output's own resolution with reconstruction off ([ADR-0064](../adr/0064-every-measurement-is-native.md)); nothing on this page counts on a later frame to clean this one.

## 7. What a designer leans on, and what is not known

The five figures: the circle in pixels is **the pupil times `K` times the difference of the inverse distances**; a background's circle tops out at **76 px for a 50 mm f/1.8 and 288 px for an 85 mm f/1.4**, both focused at 2 m on full frame, and **2.9 px for the default view** as an f/2.8 lens focused at 5 m; **1 px** may be skipped; a **4 px branch under a 20 px circle is a quarter opaque**; and a one-pixel highlight in a 20 px circle needs **126,000 lens samples** for 5%.

Not answered:

1. **The rim's profile** as numbers. The charts' axes were read and their curves were not. A lens design traced ray by ray would give them (Kolb and others 1995, unread).
2. **How a real lens's view changes with focus.** Only an equivalent thin lens from makers' figures.
3. **The cat's eye against the place in the frame**: one lens, one place (the corner), and a shape inferred from light. A photograph of a point light at several places would settle it.
4. **Axial colour measured** on a fast lens. One example's range; the paper with a method for it could not be opened.
5. **Any published time at 3840×2160**, and any figure for how far a gather at one frame is from a traced lens.
6. **Splatting the brightest pixels**: how many, and at what cost. The two talks that describe it are slide files that were not opened.
7. **The lowest blur seen on moving pictures and on highlights.** The thresholds are for still edges.

A second reading should check first the fetched pages read only through a tool's answers (section 2 says which), then the constants of the layered methods against the papers that could not be opened.
