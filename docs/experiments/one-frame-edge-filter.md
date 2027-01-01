# A filter of one frame's edges, grounded and designed

2026-12-23, roadmap R478. **Read and designed, and a first stage built, not measured.** On
2026-12-31 it was built, its cases run without a device and its drawn cases on a card; one of them
failed by its own reference and is mended, and no card has run the mended case. With the
accumulation off, which is the default, a picture has no smoothing of any kind: the visibility
buffer keeps one triangle a pixel. Every method [the temporal page](temporal-sampling.md) weighs needs frames. This page asks what one frame can give, reads the published filters of one
frame, chooses a form for this renderer and says what has to be measured before it is worth a
default. The second half of the row, a mild sharpening after a reconstruction, is a later stage:
[below](#what-is-left-for-a-later-stage) says where it would sit, and nothing of it is written.

What was built is on [the renderer's page](../subsystems/renderer.md#the-edge-filter).

## What the frame has today

**The figures it is judged by** are [the temporal page's](temporal-sampling.md#how-it-was-measured),
and they are two:

- **Error.** One drawn frame against the average of 64 frames of the same view, each drawn at one of
  8 × 8 offsets inside a pixel and averaged in linear light as the display shows it. The difference
  is in display codes of luma, given as its rms, its median and the share of pixels over 8 codes.
- **Flicker.** The rms change from frame to frame under a pan of an eighth of a pixel a frame, as
  drawn, against the same change of the averaged picture. The averaged picture's is what a
  perfect picture would do; the rest is aliasing.

| View, accumulation off (2026-11-14) | Error: rms, median, share over 8 | Flicker: drawn, averaged |
|---|---|---|
| leaf cards near (30 m), frame | 16.4, 1.1, 23 % | 16.2, 3.4 |
| leaf cards mid (121 m), crowns | 29.2, 13.3, 64 % | 30.3, 4.3 |
| leaf cards far (411 m), crowns | 28.8, 9.4, 53 % | 35.6, 3.1 |
| forest hillside at 670 m | 10.1, 2.9, 28 % | 12.3, 1.2 |
| forest near, ground and trunks | 2.6, 0.0, 1.2 % | 2.7, 0.8 |

On the leaf cards 94.8 to 99.4 % of the squared error stands in pixels that hold an edge between
instances or against the sky. That is where a filter of edges acts, and it says nothing of how much
such a filter can take away: a crown at 121 m has eight or more triangles in 9.7 % of its covered
pixels, and what one sample did not hit is not in the frame to be found.

**The frame's end.** The resolve shades every pixel of the visibility buffer. With no frame pass it
writes the target's code values itself. With one it writes exposed linear light into a half-float
image, and [the encode](../subsystems/renderer.md#frame-passes) draws that image into the target: the
eye's adaptation, the white balance, the display's curve, the UI on an HDR target, the transfer, the
dither and the one quantization ([ADR-0052](../adr/0052-the-picture-is-quantized-once-with-dither.md)).

**What the frame knows of a pixel.** One 64-bit word: a reversed-Z depth in the high half, and in the
low half the (instance, cluster) pair and the triangle; zero where nothing was drawn. Every
rasterizer and the ray path writes the same word. The depth is the near plane over the distance along
the view's axis, so **over a plane it is linear across the picture**. The triangle's corners can be
reached from the word through the scene's tables, as the resolve does.

## What was read

| Source | How it was read, and its terms |
|---|---|
| Jorge Jimenez, Jose I. Echevarria, Tiago Sousa, Diego Gutierrez, 2012, *Computer Graphics Forum* 31(2), 355–364, doi:10.1111/j.1467-8659.2012.03014.x | Whole: the paper's own text, from the copy the fetch tool saved of the authors' group page. © 2012 the authors and the publishers; its ideas are described here in this page's words. The program published beside it was not opened |
| Matthäus G. Chajdas, Morgan McGuire, David Luebke, "Subpixel Reconstruction Antialiasing for Deferred Shading", *I3D* 2011 | Whole: the paper's own text, from the copy the fetch tool saved of the authors' institution's, which states no licence. It prints a listing; nothing was copied from it |
| Zhong, Huo, Wang, "Morphological Anti-Aliasing Method for Boundary Slope Prediction", arXiv:2203.03870, 2022 | The abstract and a web rendering, as fetched, and the paper's own text, from the copy the fetch tool saved; arXiv's non-exclusive distribution licence |
| Alexander Reshetov, "Morphological Antialiasing", *High Performance Graphics* 2009, 109–116 | **Not read**: the publisher's library refused the fetch. Its method is described from Jimenez et al. 2012, which builds on it |
| Jimenez et al., "Practical Morphological Anti-Aliasing", *GPU Pro 2*, 2011; "Filtering Approaches for Real-Time Anti-Aliasing", SIGGRAPH 2011 course | **Not read**: the copies found, one of them a copy the fetch tool saved of the same group page, held no text that could be read; nothing here is from them |
| Iourcha, Yang, Pomianowski, "A Directionally Adaptive Edge Anti-Aliasing Filter", *High Performance Graphics* 2009 | **Not read** |
| The luminance-contrast filter and the two geometric post-processes (a stored distance to a triangle's edge; an edge found again from its geometry) | **Not read at their sources**; described from Jimenez et al. 2012, sections 2 and 5 |

The saved copies were read as documents and nothing in them was run. The sources' times and counts below
are from the two papers read whole; they are quoted for the reader and pin nothing here or in the code.

## The three families

**One: contrast of luminance.** A pixel whose neighbours differ from it in luma by more than a
threshold is on an edge; the filter finds the edge's direction from the same few lumas, walks along
it a short way and takes the colour from a point moved across it.

- *What it recovers.* A gradient along a silhouette, and along every other contrast too: a shadow's
  edge, a highlight's rim, a texture's line. It needs nothing but the picture.
- *What it does to text and fine texture.* It cannot tell a letter's stroke from a silhouette. Jimenez
  et al. say of the filters of this kind that corners and text come out rounded, and that the one
  they compared weakens features finer than a pixel to buy stability.
- *Where it fails.* On thin features, which it dims; on an edge of little contrast, which it does not
  see; on long nearly level edges past its walk.
- *Cost.* The cheapest. Jimenez et al. give 0.62 to 0.83 ms at 1920 × 1080 on a card of 2010.

**Two: the shape of the staircase** (morphological). An edge between two rows of pixels is followed
to both ends. At each end the boundary turns to the row above or the row below, or stops. From the
two turns and the distance to each, the filter guesses the straight line the staircase came from,
and the area that line cuts from the pixel is the share it takes from its neighbour.

- *What it recovers.* A straight or gently bent silhouette, nearly: the colour the pixel would have
  had if two flat colours met along the guessed line.
- *Text and texture.* As the first family where the edge comes from colour. Jimenez et al. keep corners by
  looking at the length of the crossing edge: a staircase's crossing is one pixel long and a
  corner's is longer.
- *Where it fails.* Features finer than a pixel, which one sample a pixel does not hold, and which the
  authors say plainly their one-sample form is not for; long nearly level edges, whose ends lie past
  the walk; and slopes whose steps are not of one length. Zhong et al. note that a straight
  boundary's neighbouring steps differ by at most one pixel, and that a line drawn from one step's own ends
  is therefore a little wrong and can look wavy.
- *Cost.* Depends on the picture, since the walk does. Jimenez et al. give 1.02 ms at 1920 × 1080 on
  the same card for their one-sample form, in three passes with two lookup images.

**Three: the geometry.** Either the shape is found from depths, normals or ids rather than colours,
or the edge itself is found from the triangles.

- *From a buffer of finer geometry* (Chajdas et al.): depth and normal at four or sixteen places in a pixel, and
  colour at one, spread to the others by how near their surfaces are. It works on alpha-tested fences and its cost does
  not depend on the picture. It needs the finer buffer, which is geometry drawn again; it cannot
  mend an edge inside a surface (a texture, a shadow, a highlight), and it blurs flat regions
  slightly. The authors measure 4.15 ms at 1920 × 1080 with 58 reads a pixel at four samples.
- *From the triangle's own edges* (as Jimenez et al. report them): the distance to the nearest edge is
  known exactly, so gradients are nearly perfect and hold still over time; features finer than a
  pixel are still lost, and the distance costs an extra buffer or a pass.
- *Text.* Printed on a surface it is not an edge of geometry, so it is not touched.

**What none of them does.** One frame's filter spreads what the frame holds. A leaf no sample hit is
not there, and a leaf one sample hit is one pixel whichever filter runs. A twig under a pixel wide is a row
of dots that moves under a pan, before and after.

## The form chosen

**The staircase's shape, with its edges from the visibility buffer and none from colour, in the
encode.** Three choices, each with what it gives up.

**Edges from the word, not from luma.** Two pixels of one triangle are never an edge. So nothing on a
flat sign, a painted line or a texture can be touched, **and text on a sign stays readable by
construction**, not by a threshold. It gives up the edges that are only shading: a shadow's border
and a highlight's rim stay stepped.

**What "untouched" is measured against.** Two claims, each held by its own comparison:

| Claim | Compared with | Held by |
|---|---|---|
| Off is the default frame, to the byte | the default frame itself, which the resolve encodes, of a renderer nobody told of the switch | "edge filter: off is the default frame, to the byte" |
| On, a pixel with no edge beside it is unchanged | the frame through the linear image, by the filter's own shader module with nothing to mix | "edge filter: drawn, it changes the pixels its rule mixes and no other byte" |

A case sees one build. That the default frame is also the bytes it was before the filter was written
is a comparison of two builds' captures of one scene, and has not been made.

With it on, a pixel with no edge beside it has the bytes of **the frame the filter's own shader
module draws with nothing to mix**, and that is what the drawn case compares. Two other frames are
near it and not promised to be equal to it. The encode's own module, with the filter off and another
frame pass on, is the same text compiled apart, so a value at a code's edge may take the neighbouring
code ([exact arithmetic](exact-arithmetic-in-shaders.md)). The default frame has no linear image: the
resolve encodes it itself, without the rounding to a half float in between, and it differs from a
frame through the linear image by one code at most, in 0.6 % of the channels under the stand-in sky
and 1.6 % under a sky, as `frame_pass_tests.cpp` records for any frame pass. Being exact against the
default frame would take a linear image of 32-bit floats while the filter is on, 16 bytes a pixel and
not 8; it is not written.

**The staircase, not the triangle's corners.** The word names a triangle whose corners could be read,
and an edge's place would then be exact on a silhouette. But on foliage, which is measured first,
the edge that matters is **the cut of a mask**, and that is on no triangle's edge: a pixel outside the
cut lies inside the leaf's triangle, so the corners would say it is covered. The cut is in the ids all the
same. Where the mask discarded the sample, the word is of what stands behind, so the cut reads as a
change of id and of depth like any silhouette, and one rule serves both. What is given up is the
exact place: a line's position is known to half a step of its staircase, an error of up to 1/(2n) of
a pixel for steps n pixels long. Because no corner is read, no position is, neither the 16-bit grid
nor the deformed-vertex pool, and a swaying leaf is filtered as it was drawn.

**No contrast term.** Adding one, held to edges the ids do not name, would smooth shadow borders. It
would also be the only part of the filter that can touch a letter, since a letter and a shadow's
border are the same thing to it. It is left for a later stage with a rule that would keep it from text
(for instance only where the shadow ray's answer changed, which the resolve knows and the picture
does not).

### When two pixels have an edge between them

Four pixels in a line, a₋, a, b, b₊, the pair in question in the middle. With *d* the word's depth,
and a **footprint** the width of a pixel at the nearer of the two surfaces:

1. The same pair and triangle: **no edge**. Exactly one of the two empty: **an edge**.
2. The step in depth from a to b, in footprints, is compared with what a's own slope (from a₋) and
   b's own slope (from b₊) would have made it. It is **a break** where it misses both by more than one
   footprint, plus the slope itself. One surface seen at a slant, a ground of many tiles or a wall of
   many triangles has a step that its slope explains, and is no edge.
3. Without a break, where a₋ and a are one triangle and b and b₊ are another, the two slopes are
   those of two planes, and the angle between them along the line of pixels is known. Past
   **30 degrees** it is **a crease**: the corner of a room, the ridge of a roof.

The one footprint and the 30 degrees are this page's choices, not a source's, and are the first things
to look at when it is drawn. The rule gives the same answer read from either end, to the bit, and
that a different instance alone is not an edge is deliberate: neighbouring ground tiles are
different instances of one ground.

**What it misses**, on purpose or not: a crease between triangles smaller than two pixels; a leaf
less than a footprint in front of the next (6.5 cm at 121 m, at the 3840 × 2160 target's 0.5346 mrad a
pixel); surfaces whose depths happen to lie on one line; two materials that meet in one plane.

### How much of the neighbour a pixel takes

The edge is followed both ways, **at most 8 pixels each way**, while it is the same kind with the same
side nearer. At an end the boundary continues one row up, one row down, or neither.

- **It turns opposite ways at its two ends**: a step of a slanted line. The line is taken to cross half
  a pixel up at one end and half a pixel down at the other, so each half of the step is a wedge: ½ at
  the end, falling to nothing at the middle. A pixel takes the wedge's area over its own column.
- **One end is found and the other is not**: the one wedge.
- **Both ends turn the same way, or neither end is found**: nothing. A bump, a lone pixel, a
  building's corner and a level edge are left alone, so a filter run over a thin crown does not eat
  its outline.

For a line whose steps are all n pixels, n at most 8, that is exactly the area a line of that
slope cuts from each pixel, with the line's place known to 1/(2n) of a pixel.

**Whose this is.** That a stair's shape is read from how it turns at its two ends, and that coverage
follows from it, is the published method as Jimenez et al. 2012 describe it. The wedge's area is
plane geometry worked out here, and a case holds it against a line's exact coverage. The reach of
8, the cap of ½ on a pixel's sum, and the even split where two axes tie are this page's choices
and have no source: the reach bounds what a pixel reads, the cap keeps a pixel mostly its own.

**Three properties one would ask of such a filter, and what is true of them:**

- *The weight on an edge through a pixel's centre is one half.* It is one half in the limit: beside
  a step's end the line passes the centre's height and the area over the pixel's own column is
  ½ − 1/(2n) of a pixel. No single edge gives ½ or more, so a pixel never becomes mostly its neighbour.
- *It moves smoothly as the edge moves.* A line that slides by less than a column changes no pixel by
  more than 1/n of the difference of the two colours, where the unfiltered picture changes by the whole
  difference. This is the flicker figure's mechanism, and its limit: at n = 1 nothing is gained.
- *A blend keeps the mean of its two pixels.* **Not pair by pair, and it should not.** The area under a
  line that passes a pixel's centre is ½ in that pixel and 0 in the next, so an exact filter does not
  keep a pair's mean either. What is kept is the step's: a step's two wedges are equal, so what its
  upper row gains its lower row loses, whatever the lengths of the steps beside it. A *row* is not kept
  where its two steps differ in length: it moves by an eighth of the difference. The picture's sum moves
  in three places: a boundary of n pixels with one turning end only (n/8 of the two colours'
  difference), a pair whose two pixels choose different axes, and a pixel at the cap.

**A line one pixel wide is kept.** A straight one is not touched at all. A slanted one is two edges
back to back: at a step's end the pixel takes from the background on one side and the pixel beside it takes
from the line on the other, the same amount, so every column holds the same light as before, spread
over two rows. The sum of a pixel's weights is capped at ½ besides. A lone pixel is unchanged to the
bit.

**At 45 degrees** every step is one pixel and is an edge along both axes. The filter works along one
axis a pixel, the one with more to give, and takes half of each where they are equal, so nothing is
counted twice.

### On a leaf's cut edge, exactly

A leaf wide enough to have an outline (the near view, a card 15 pixels long) is filtered along the outline
where the outline runs straight for a few pixels and what is behind it is more than a footprint away
or is the sky. At 121 m a card is 3.7 pixels long and at 411 m about one; most runs there are one or
two pixels with both ends turning alike or not at all, and most such pixels are **left as they are**.
The crowns' figures are therefore expected to move little, and that is a guess until they are
measured. It may be that the filter earns its cost on buildings alone, which is why the measurement below has both.

### Where it stands in the frame

**In the encode, on the light the display shows, before the transfer.** The order is: the exposure, the
white balance, the display's curve and its clip, **the edge filter**, the interface (an HDR target's),
the transfer, the dither, the one quantization. The centre pixel and each neighbour the filter takes
from go through the first three, each by itself, and are then mixed. The clip is part of it: with no
sky the curve is the identity, and an SDR display still shows no more than its white. A neighbour that
is the stand-in sky's flat clear is taken as the target shows it, neither exposed nor balanced.

- *Why after the curve.* A blend stands for light that reaches the eye through one pixel, and that is light
  after the curve. It is also what the reference of the two figures is: frames averaged in linear light
  decoded from the display's codes. One edge, a lamp of 16 beside a night sky of 0.01, on an SDR display
  whose curve rolls off from 0.6 (0.6 + 0.4 (1 − exp(−(x − 0.6) / 0.4)) above it) and whose transfer is a
  1/2.2 power; the bare sky is code 31 and the bare lamp 255:

  | The lamp's share | Mixed after the curve | Mixed before it |
  |---|---|---|
  | ½ | (1.0 + 0.01) / 2 = 0.505, code **187** | 8.0, toned 1.0, code **255** |
  | ⅛ | 0.125 + 0.875 × 0.01 = 0.134, code **102** | 2.01, toned 0.988, code **254** |

  Before the curve every share of the lamp is as good as white, so the staircase is only moved out by a
  pixel and stays a staircase. After it the codes are a ramp.
- *Why no pass of its own.* A pass before the encode would write a second image and the encode would
  read it, 8 bytes a pixel each way, and after the encode the picture is quantized.
- *On an HDR target* it is the same place: linear light in units of paper white, up to the display's
  peak, before PQ or scRGB. A *linear* target has no curve, and the exposed light is mixed as it is.
- *With another curve.* The curve is applied to each tap and never inverted, so a curve that has no simple inverse
  asks nothing of the filter but to be called in the same one place. The look's
  ([its page](display-transform-grounding.md#the-order-and-where-the-later-stages-go)) is such a curve and is
  called there, in the encode's module for the two together: the look on each tap, and then the mix.

**Not with sampling over time.** An accumulated picture already holds many samples a pixel, and its
visibility word is one frame's at an offset, so a mix along that word's staircase would move with the
offset. The switch stands aside when the accumulation or a named reconstruction is on.

**Not in a Panini view**, whose picture is resampled from a wider source, so a pixel's neighbours are
not the word's.

### The stage's limits

- **PQ over 10,000 nits** is the one place where a tap is not what the display is given. The PQ transfer
  clamps there, after the matrix to its wider primaries, where a tap cannot repeat it. It takes a peak
  set no higher than paper white, so that the curve is the identity, and light over 50 at a paper white
  of 200 nits. Left as it is.
- **The stand-in sky's clear on an scRGB target** is up to a half float's last place apart between a tap,
  which reads the linear image's, and the sky beside it, which is the target's own, since one light is
  stored at two scales: a comparison reads each where the shader does.
- **Pixels whose answer a rounding decides.** The rule compares floats in two places and two axes in a
  third, so two devices may answer a few pixels differently. The shader marks the depths' differences so
  that no compiler regroups them ([exact arithmetic](exact-arithmetic-in-shaders.md)); their rounding,
  the divisions and the crease stay the device's. On the drawn case's view, by a calculation
  on the CPU over its hills and not from the renderer: about 315 of 57,600 pixels. In 301 the two axes
  tie, and those are held to one of the three answers a tie allows. The other 14 hang on the edge rule
  itself; the rule mixes none of them, and they are the only unmixed pixels the case excuses. The case
  prints its own two counts, **and they come from the picture's words alone, so no card's arithmetic can
  raise them**. If a card prints many more, over 700 say, do not widen the allowance: the picture is
  another one, so look at the camera, the hills' level of detail and the two thresholds first, and
  until that is found take the case as holding little.

### What it reads

| Pixel | Words of 8 bytes | Colour taps |
|---|---|---|
| no edge on its four sides | 8 loads of 5 words | 1 |
| the most it can read | 336: four sides, each 4 words and two walks of 8 steps with 4 words a step and 8 at the end | 5 |

The walk is a loop whose length the picture decides, with a fixed cap: 8 steps. Nothing else is
data-dependent. A picture of level edges and one of foliage will cost differently, and both are in
the measurement. A second form is known if the walk is too dear: the four sides' kinds written once
into a byte a pixel by a pass of their own, and walked there.

With the filter off nothing of this exists. With it on and no other frame pass, the frame also
gains the linear image (8 bytes a pixel, 66 MB at 3840 × 2160) and the encode's draw, which it did
not have. That is part of the price and has to be in the pair.

## What has to be measured

Nothing here is a result. In this order, each at native resolution with reconstruction and
accumulation off ([ADR-0064](../adr/0064-every-measurement-is-native.md)):

1. **The two figures on foliage**, by the temporal page's method as it stands: the 64 offset frames of
   `content/test-scenes/leaf-cards` near, mid and far, and the pan from the same frames, with the filter
   off and on. The *drawn* frame is filtered, **the reference is the average of the unfiltered frames in
   both columns**: an average of filtered frames would judge the filter by itself. The dither and the
   bounce are off, as they were.
2. **The same on a built scene**: `content/test-scenes/village` from a held camera on a roof line and a
   gable, and `content/test-scenes/glass-street` for long level edges.
   Two rectangles a view, one round straight edges and one over a flat wall, whose figure must not move at
   all. **This is how it would show it is worth having on buildings alone**: the flicker figure falls by a
   large part of the distance to the reference there, and hardly on the crowns.
3. **Text on a sign.** The tree has no sign with letters. A quad with a text image, face on and at 45
   degrees, its capitals 8, 12, 16 and 24 pixels high, inside a frame that stands off the wall. The letters'
   pixels must be the same bytes with and without the filter; only the frame's outline may move. **The
   arm without it is drawn by the filter's own module with nothing to mix**, by registering a frame pass
   that takes the filter's block back, as the drawn case does. Against the default frame, which the
   resolve encodes itself, a few pixels differ by a code for the half float in between, and that is the
   frame passes' and not the filter's.
4. **The cost pair** at 3840 × 2160 under traced primaries and shadows with the bounce on: the frame with the
   filter off and on, on the forest and on the village, from a quiet machine. The encode's zone holds the
   filter's own time; the frame's total holds the linear image as well.
5. **By eye**, beside its cost: the owner's, before any default moves.

## What is left for a later stage

- **Sharpening after a reconstruction.** It belongs where the reconstruction's picture is handed to the
  encode, as a pass that writes an image of its own (`FramePassReport::color`), before the curve, and is
  bounded by the neighbourhood's own least and most so that it cannot ring. It is another switch, and has nothing to
  do with this filter, which stands aside there.
- **A shading term**, only with a signal that is not colour, as above.
- **The triangle's corners on a silhouette**, for an edge's exact place where the staircase is long and nearly level.
  It costs the scene's tables, the position grid and the deformed pool at both pixels of an edge.
- **A walk longer than 8 pixels** for level edges, by the second form above.
