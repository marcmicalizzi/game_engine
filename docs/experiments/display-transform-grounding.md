# A display transform with a look: grounding and the first stage

- **Question (roadmap R472)**: how does a scene's light become a display's tones with a toe, a contrast and a shoulder, so that a bright saturated colour fades to white and keeps its hue, on an SDR and an HDR display by one definition?
- **Date:** 2026-12-23. Read, derived and written as text; **nothing was compiled, drawn or timed**. Every figure about the curve below is arithmetic in double precision on the CPU and says so; the cases that hold them are named and had not run when this was written.
- **Decision:** the curve is applied to a colour's **largest channel**, a rational toe and contrast about mid grey and a rational shoulder to the ceiling; the light the shoulder holds back turns the colour towards white along a line of constant hue in **Oklab**; the gamut step is **one uniform scale**, never a clip a channel. It is a switch, off by default. The graded table and the lens's four terms are later stages; [where they go](#the-order-and-where-the-later-stages-go) is settled here and nothing of them is written.
- **Home:** [renderer, "The look"](../subsystems/renderer.md#the-look); the function is `domain/gfx/shaders/look.slang`, its CPU mirror `gfx/look.h`, its double reference `domain/gfx/tests/look_reference.h`.

## What stands today

The encode takes exposed linear Rec. 709 light (1.0 a white card, 0.18 mid grey) through `display_tone1` one channel at a time: nothing below the knee (0.6 under a sky, 1 without one), then `knee + (ceiling − knee)(1 − exp(−(x − knee)/(ceiling − knee)))`. The ceiling is 1 for SDR and the display's peak over its paper white for HDR (1000 over 200 nits by default: 5). It has no toe and no contrast, and a curve a channel does two things to a bright colour, which are two faults and not one:

- **It turns the hue** of any colour whose three channels differ and are not zero. The largest channel stops rising first and the others catch up one after another, so the colour walks towards the display's secondary between the two largest, and only then to white: an orange turns yellow, a sky blue turns cyan.
- **It never whitens a pure primary or secondary.** A channel that is zero stays zero, so a display's own red at 64 times the white card is the same red. The row was seeded on the reading that the pure primaries are what skews; by arithmetic they do not turn at all (0.00°), and the skew needs a little of the other channels, which every real light and paint has.

## How the eye sees a bright colour

Each source is listed with how far it was read under [Sources](#sources-how-far-each-was-read-and-its-terms).

- **Hue moves with luminance** (the Bezold–Brücke shift): the same wavelength made brighter looks more yellow above about 500 nm and more blue below it. **Hue moves with added white** (the Abney effect): white added to a red light looks yellower, to a green light yellower, to a violet light bluer. Both directions are from encyclopedia articles alone, which give no magnitude this page takes; the measurements behind them (Purdy 1931, Abney 1909) were not read.
- **So a straight line to white in linear light is not a line of constant hue.** By arithmetic in Oklab, mixing white linearly into a display primary turns its hue by as much as 22.1° for blue, 11.9° for red and 2.6° for magenta. Hung and Berns (1995) measured constant-hue loci directly (24 hues, 9 observers) and report the largest errors of the older spaces near blue.
- **Mantiuk and others (2009)** asked viewers to match colours after a tone curve. Interpolating towards grey at constant luminance keeps the lightness and turns the hue, most for red and blue; raising the channel ratios to a power turns it less and distorts the lightness.
- **Report ITU-R BT.2390-8** says the same of a display transform: a curve a component distorts saturation and, less, hue, and a highlight from a coloured light is expected to shift towards white as the shoulder is reached.

**What "fades to white and keeps its hue" means here**: the angle of (a, b) in Oklab is held, and the chroma falls as light is lost to the shoulder.

### The space, and where it is poor

**Oklab** (Ottosson 2020): cone-like responses from linear light by a 3×3, a cube root, and a second 3×3. Its hue was fitted to the uniform-perceived-hue data the IPT space was fitted to, and the author's own table gives a root-mean-square hue error of 0.49 against 0.48 for IPT, 0.43 for JzAzBz, 0.59 for CAM16-UCS and 0.69 for CIELAB. It was chosen for four reasons:

1. its hue error is with the best of the table;
2. it **scales with exposure**: light times k is Oklab times k^(1/3), so a uniform scale of linear light moves no hue, which is what makes the gamut step free;
3. it needs one cube root a channel and no other transcendental;
4. its matrices are published in the public domain, or MIT at the reader's choice.

Where it is poor, or not known:

- **Saturated blue.** The author notes the blue corner had to be constrained to keep it from folding in; CSS Color 4 chooses it because CIELAB's hue is wrong between about 270° and 330°, where blue turns purple, and critics of Oklab report the opposite tendency (seen in a search summary only). A blue light is therefore the first picture to judge by eye.
- **Its lightness and chroma were fitted to pairs generated by CAM16**, not to observers.
- **It claims nothing for HDR.** It was designed for a normally lit surround and a display's usual range. The curve uses it at a unit largest channel only and never at 1000 nits, so the space is asked about chromaticity and never about absolute light; that is a mitigation chosen here and not a proof.
- **It has no term for the Bezold–Brücke shift**, nor has this curve: a colour shown darker than the scene's is not turned back.

## Published display transforms

| Source | What it maps | Toe, middle, shoulder | What it does to hue |
|---|---|---|---|
| Reinhard, Stark, Shirley, Ferwerda 2002 | luminance, the key at 0.18 | none; `L/(1+L)`, and a form that burns out at a named white | luminance alone is mapped, so the channel ratios are held and nothing whitens; a colour can leave the gamut |
| Report ITU-R BT.2390-8 §5.4.1 | a mastered PQ signal to a display's own black and peak | a black lift; 1:1; a Hermite spline from a knee at 1.5 max − 0.5 in PQ | may be run in ICtCp, Y′CbCr, YRGB or RGB; the report says a curve a component turns colours, and that ICtCp was built to hold hue |
| Khronos PBR Neutral Tone Mapper | base colour to an SDR display | a small Fresnel offset at the dark end; 1:1 to 0.76; a rational to 1 on the largest channel | mixes with white in linear light: chromaticity runs straight to white, which is not constant hue by the arithmetic above |
| Academy Color Encoding System 2 output transforms | a scene to a display of any peak | a tone scale on lightness J of a hue-linear appearance model | chroma M compressed with J and hue held, then a gamut compression; the display's peak is a parameter |

Three things were taken from the table. The curve on **the largest channel** (the neutral tone mapper's): it reaches the ceiling exactly when the display does, so nothing is clipped a channel. **Tone first, chroma after, hue held, the peak a parameter** (the output transforms'). And the **shape of the shoulder**, `room · x/(room + x)`, which is Reinhard and others' equation 3 moved to start at a knee with slope 1.

What was not taken: a luminance curve, because a saturated blue at a middling luminance is already past the display's blue; the appearance model, whose cost is several powers a pixel; and the output transforms' own tone scale, whose page could not be fetched and was not read.

The papers behind the photographic curve (Hurter and Driffield 1890) and the perceptual argument for a system contrast over one (Tumblin and Rushmeier 1993), and the standard for the PQ signal itself (SMPTE ST 2084), were **not read**; no figure here is theirs. Recommendation ITU-R BT.2100 is used only as BT.2390 quotes it.

## What a toe and a contrast are for

A picture is watched dimmer than the scene it stands for and in a surround that is not the scene's. BT.2390 gives the conventional television chain an end-to-end gamma of about **1.2** against a dim surround, more for a dark cinema (1.6 to 1.8), and less as the surround brightens; its reference surround is 5 cd/m². That is a slope above one in log light against log light: the contrast here, turned about mid grey so that the exposure's own meaning stays.

A display's black is not dark: its own leak and the room's reflection add light, and a straight line spends its codes there on differences nobody sees. A toe gives a deep shadow a slope below the middle's so that the contrast at the middle is paid for in the dark. It lifts nothing: **black stays black**, and a display's own black level is the display's calibration and not the scene's look.

## The curve

With `p` the largest channel of the exposed colour, `g` = 0.18, and the four named numbers:

1. **Toe and contrast**: `y = m p (p + a)/(p + b)`. With d = contrast − 1, B = 1 − d/(1 − toe) and A = B + d: a = g(1/A − 1), b = g(1/B − 1), m = A/B. By construction y(g) = g, the log-log slope at g is the contrast, and the slope at 0 is the toe. A contrast of 1 gives a = b = 0 and m = 1, the identity. One rational carries both, so the contrast is bounded by the room the toe leaves: at most 1 + 0.9(1 − toe).
2. **Shoulder**: `s = min(y, k) + r x/(r + x)` with x = max(y − k, 0) and r = ceiling − k. Value and slope are continuous at k, and s < ceiling.
3. **Way to white**: with the held light h = fade (y − s), the share of white is `w = h/(s + h)`. The colour over its largest channel goes to Oklab, a and b are scaled by 1 − w at its own lightness, and it comes back. A line from a colour to the grey of its lightness is constant hue by the space's definition.
4. **Gamut**: a colour on its way to white can leave the display's gamut by a little: a channel no lower than −7·10⁻⁴ of the largest by arithmetic (pure blue, w near 0.1), which is set to zero. Then **one uniform scale** puts the largest channel at `s`. That scale moves no hue, and the ceiling is met without a clip a channel.

A grey has its three channels equal, so every difference in step 3 is exactly zero and the three outputs are one number.

**One definition for SDR and HDR.** The ceiling enters step 2 alone. Under the shoulder the two pictures are the same bytes; above it a higher ceiling holds back less light, so a colour whitens later and along the same line.

| exposed grey | 0.01 | 0.18 | 0.36 | 1 | 2 | 4 |
|---|---|---|---|---|---|---|
| shown, ceiling 1 | 0.0056 | 0.18 | 0.405 | 0.847 | 0.933 | 0.968 |
| shown, ceiling 5 | 0.0056 | 0.18 | 0.405 | 1.162 | — | — |
| today, ceiling 1 | 0.01 | 0.18 | 0.36 | 0.853 | — | — |

(Arithmetic; the dashes were not computed. A white card under HDR is shown at 1.16 of paper white, because the contrast lifts it: that is the look's choice and a thing to judge.)

### The numbers and whose they are

| Number | Value | Whose |
|---|---|---|
| mid grey, the pivot | 0.18 | the engine's exposure, and Reinhard and others' key |
| contrast | 1.2 | BT.2390's television system gamma, dim surround |
| shoulder's start | 0.6 | the engine's own sky shoulder, so the roll-off begins where it did |
| toe | 0.5 | **chosen here**: a shadow's slope half the scene's |
| fade | 1 | **chosen here**: all of the held light whitens |
| most contrast for a toe | 0.9 of its room | **chosen here**: at 1 the curve is singular |
| shoulder's bounds | 0.18 to 0.95 | **chosen here**: mid grey is never compressed, and SDR keeps room above the knee |

### The cost, counted and not timed

About 106 scalar operations and eight divisions a pixel, no transcendental and no branch, where the shoulder it replaces takes three exponentials. The cube root is `(0.1277 + 1.3145x)/(0.47 + x)` and one step of Halley's iteration: within 5.9·10⁻⁶ of the true root, relative, over [0.05, 1], where the cone responses of a colour with a unit largest channel lie. The transfer curve after it is what it was. A look also costs the linear image and the second full-screen draw that any frame pass costs ([renderer, "Frame passes"](../subsystems/renderer.md#frame-passes)), which will be most of it.

## The hue ramps

Each colour was pushed from 0.18 to 92 times the white card. The angle is Oklab's, counted while the chroma is above 0.02, CSS Color 4's just noticeable difference in that space.

| Colour (linear, largest 1) | per channel, SDR | per channel, HDR | the look, either |
|---|---|---|---|
| red (1, .10, .02) | 71.2° | 63.3° | ≤ 0.02° |
| green (.10, 1, .25) | 44.9° | 44.5° | ≤ 0.02° |
| blue (.02, .10, 1) | 68.7° | 55.6° | ≤ 0.02° |
| yellow (1, .75, .05) | 11.0° | 10.4° | ≤ 0.02° |
| cyan (.05, .75, 1) | 18.1° | 17.7° | ≤ 0.02° |
| magenta (1, .05, .60) | 15.6° | 15.2° | ≤ 0.02° |
| skin-like (1, .55, .40) | 33.5° | 31.2° | ≤ 0.02° |
| sky-like (.275, .525, 1) | 47.8° | 48.1° | ≤ 0.02° |
| the six pure corners | 0.00°, and no whitening | 0.00°, and no whitening | ≤ 0.155° (blue) |

(Arithmetic. The skin-like and sky-like colours are chosen here and measured from nothing.) The **bound is 0.25°**: the worst found, 0.155°, is the pure blue's, 0.121° of it the channel set to zero in step 4 and the rest the rational root; the margin is for the float's rounding and the ramp's steps between those tried. For scale, CSS Color 4 gives an example of a clipped colour turned by 5.8° and finds it acceptable to look at (§14.1.1).

## The bands

The look is computed in float ahead of the transfer curve, the dither and the one quantization ([ADR-0052](../adr/0052-the-picture-is-quantized-once-with-dither.md)), so it adds no quantization of its own. A toe makes codes scarcer in the dark per stop of light and cannot widen a step beyond what its input holds, and its input is the linear image's half float. Over every half from black to mid grey, undithered: 118 codes of 255 with the look and 118 without, 470 of 1023 and 470, and no code skipped in either (arithmetic). What the count does not hold is a slow gradient's **width** of band in the toe, where a slope of 0.5 makes a band up to twice as wide; the dither is what removes bands of any width, and a picture has to show it.

## The order, and where the later stages go

scene light → resolve → the frame passes (medium, reconstruction) → exposure → white balance → **the look** → an edge filter over the finished picture (R478), if one runs → the interface at paper white → transfer curve, dither, quantization.

- **The look is before an edge filter** because a blend stands for the light that reaches an eye through one pixel, and that is the light after the curve: mixed before it, a dark branch against a bright sky takes a share of a radiance the display never shows. The space is therefore the look's own output, linear light over the display's white, before the interface, whose text a blend would soften, and before the dither, which it would average away. A filter inside the encode does that by toning each neighbour it takes from, so it calls the look where it would call the shoulder; no inverse of the curve is needed, which matters because the way to white has none that is cheap. What it costs is the curve again for each neighbour taken, at the pixels on an edge alone.
- **The grade's table** (lift, gain, saturation, baked small) is read right after the curve, over the ceiling, in the transfer curve's encoding, so that a small table's cells are spaced as the eye reads and one table serves both ceilings. Before the interface.
- **Distortion and chromatic aberration** move where the linear image is read. **Vignette** multiplies linear light before the curve, as a lens does. **Grain** is added with the dither, in the encoded domain, and is not a substitute for it.
- A game that fades a look needs the terms in a block a frame slot owns, as the white balance's are. This stage bakes them into the pipeline at the load.

## What the cases hold

`domain/gfx/tests/look_tests.cpp`, no device: the slopes at black and at grey; the join in value and slope; every positive half as a grey equal to the bit in its three channels and under the ceiling; the float form within 3·10⁻⁴ of the ceiling of the double reference (1.3·10⁻⁴ by arithmetic, pure blue); the root; the ramps above, at both ceilings, the look inside 0.25° and today's shoulder outside 9°; the corners, which fade under the look and never under the shoulder; equal bytes at two ceilings under the shoulder; and the codes. `systems/renderer/tests/look_tests.cpp`: whose look it is and what a file may say (no device), and on a device that no look is the frame to the byte and that a look's picture is the mirror's curve; and, in a build that has the edge filter's setting, that with both on neither does nothing.

What none of them holds: that the look is **better to an eye**, which is pictures on both kinds of display; that Oklab's hue is right for a blue light at 1000 nits; and what it costs.

## Sources, how far each was read, and its terms

| Source | Read | Terms |
|---|---|---|
| B. Ottosson, "A perceptual color space for image processing", 2020 | the author's page through a fetch's summary; the matrices and the error table | public domain, or MIT (its licence file read) |
| W3C, CSS Color Module Level 4 | §§ on hue, clipping and gamut mapping, through a fetch's summary | W3C document licence |
| Report ITU-R BT.2390-8, 2020 | the text, from the PDF | ITU copyright; cited by section, nothing reproduced |
| Recommendation ITU-R BT.2100-2 | fetched, **not read** | ITU copyright |
| Khronos PBR Neutral Tone Mapper Specification | the specification | document CC BY 4.0; its repository Apache-2.0, read first |
| Academy Color Encoding System 2, output transform documentation | the overview pages; the tone scale's page answered 404 and was **not read** | CC BY 4.0 |
| E. Reinhard, M. Stark, P. Shirley, J. Ferwerda, "Photographic tone reproduction for digital images", 2002 | the text, as the University of Utah's technical report | copyright the authors'; equations cited |
| R. Mantiuk, R. Mantiuk, A. Tomaszewska, W. Heidrich, "Color correction for tone mapping", 2009 | the text, from an author's university page | copyright the authors and publishers; equations cited |
| P.-C. Hung, R. S. Berns, "Determination of constant hue loci for a CRT gamut and their predictions using color appearance spaces", 1995 | the abstract, through a search's summary | publisher's |
| Abney 1909, Purdy 1931 | only through encyclopedia articles (CC BY-SA, nothing copied) | — |
| Ebner and Fairchild 1998; Safdar and others 2017; Bartleson and Breneman 1967 | named by the sources above, **not read** | — |

No listing was copied from any of them; the curve's formulas are derived here, and Oklab's two matrices are the published ones. The error table's figures are the space's author's own measurements of a rival set, and were not repeated.
