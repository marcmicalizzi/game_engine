# A sky from a photograph: a panorama's units, its clipped sun, and a test of known light

Roadmap R460 (2026-12-25). **Read and derived by hand; nothing built, run or measured.** This page
says what a measured panorama's numbers mean, what is lost when the camera clips the sun and how
published work puts it back, how the sun is taken out as a directional light, how many harmonics
the rest needs, what ranges a check can hold a file to, and what a white and a mirror ball must
show under light that is known exactly. The sky as it is today is [sky](../subsystems/sky.md),
[ADR-0048](../adr/0048-the-sky-is-a-providers-model-drawn-by-the-renderer.md) and
[the renderer's sky](../subsystems/renderer.md#the-sky). The sun's and the sky's light on the
ground, by height and turbidity, is already grounded in
[sun and sky on level ground](sun-and-sky-on-level-ground.md) and is taken from there.

Every figure below is marked **read** (in the source's own text), **account** (a tool's summary of
a web page, not its text), **derived** (worked here, with the arithmetic) or **guessed**.

## What the row needs answered

1. What a panorama's pixel is worth, and what the file or the scene must say for the engine to know.
2. How far the sun's disc exceeds a bracketed photograph, and the published ways to recover it.
3. How the sun becomes one directional light, and what stays in the picture.
4. How many harmonics the remaining light needs, and which way round the picture is.
5. What ranges a check can refuse a file by.
6. What a white ball and a mirror ball show under light with a closed form.

## What was read

| Source | How read | Terms as read | Used for |
|---|---|---|---|
| Stumpfel, Tchou, Jones, Hawkins, Wenger, Debevec 2004, *Direct HDR Capture of the Sun and Sky*, AFRIGRAPH | the paper's text, whole, at a co-author's group's host | none found | the capture, the sun's excess, the extraction |
| Stumpfel 2004, master's thesis, Caltech | text, in part (chapters 2 to 4) | © the author, all rights reserved | recovery from a diffuse ball against direct capture |
| Debevec 2003, course slides on a sun probe, SIGGRAPH | text, whole | none found | the disc's geometry; the recovery's error |
| Debevec, Graham, Busch, Bolas 2012, *A Single-Shot Light Probe*, SIGGRAPH talk | text, whole (one page) | none found | recovery from diffuse strips |
| Debevec and Malik 1997, *Recovering High Dynamic Range Radiance Maps from Photographs*, SIGGRAPH | text: abstract, §2.5, §2.6 | none found | the unknown scale |
| Inanici 2010, *Evaluation of High Dynamic Range Image-Based Sky Models in Lighting Simulation*, LEUKOS 7(2) | text, whole | © Illuminating Engineering Society of North America | calibrating a sky by one illuminance; extraction; its error |
| Safranek and Davis 2020, *Sources of Error in HDRI for Luminance Measurement: A Review of the Literature*, LEUKOS | text, in part, a national laboratory's archival copy | none seen in what was read | calibration by a target; overflow |
| A conference paper on overflow in daylit rooms (companion to Jakubiec et al. 2016; its authors are not in the text that comes out) | text: abstract, headings and appendix only | none found | raising clipped pixels to a metered illuminance |
| Zhang, Sunkavalli, Hold-Geoffroy, Hadap, Eisenmann, Lalonde 2019, *All-Weather Deep Outdoor Lighting Estimation*, CVPR (arXiv 1906.04909) | text, to §6.2 | none found | a fitted sun; the sun's place |
| Hold-Geoffroy, Athawale, Lalonde 2019, *Deep Sky Modeling for Single Image Outdoor Lighting Estimation*, CVPR (arXiv 1905.03897) | text, most | none found | the range needed; resizing; the sun's place |
| Ramamoorthi and Hanrahan 2001, *An Efficient Representation for Irradiance Environment Maps*, SIGGRAPH | text, whole | none found | nine harmonics and their error |
| Treado, Remmert, Bean 1986, NBSIR 85-3251, National Bureau of Standards | the scan's recognised text, in part | none found | zenith luminance by sky type |
| Ward Larson, the reference of the shared-exponent RGBE picture format | text, the picture chapter's header and value passages | none found | what an RGBE file's value is |
| The format's own introduction to OpenEXR | **account** | © OpenEXR, a Series of LF Projects | what an EXR's 1.0 is |
| The same group's page for its high-resolution probes | **account**; no image opened | © USC Institute for Creative Technologies; none for the images | the latitude-longitude mapping |

**Not opened, and pinning nothing**: Lalonde and Matthews 2014 (3DV) and Hold-Geoffroy et al. 2017
(CVPR), both over the reading tool's size limit, the second also refused by the conference's host;
Kider et al. 2014 (ACM TOG 33(6)), three timeouts; Jakubiec et al. 2016 (CIE conference), an error
(400) from the archive that holds it; Karayel, Navvab, Ne'eman and Selkowitz (LBL-15622), whose abstract page carries no figure and whose full text is a scan with no text in it.

## 1. Units

A bracketed photograph recovers radiance **up to one unknown factor**, one a channel when the
channels are recovered apart, so an uncalibrated panorama can carry a colour cast as well as an
unknown scale (Debevec and Malik, §2.5 and §2.6, read). Four published ways fix it:

| Way | Input | Reported accuracy | Source |
|---|---|---|---|
| A target | a metered neutral card in the picture, one linear factor | not given with the method in what was read | Safranek and Davis, read |
| A luminaire | a source of known radiance photographed with the same settings | called precise, no figure | Debevec and Malik, read |
| **One illuminance** | the horizontal illuminance beside the camera; one linear factor that makes the picture's own integral agree | none given for this way; the 10 % the paper quotes is of bracketed photographs in general, from earlier studies | Inanici, read |
| Exposure alone | film speed, aperture, shutter | called approximate, no figure | Debevec and Malik, read |

Falloff matters before any of them: a lens lost up to 73 % at the edge at f/2.8 and under 5 % from
f/6.3 (Safranek and Davis, read, citing Cauwerts et al. 2012). An edit that drops the file's
exposure lines drops its calibration with them (the same review).

What a file states:

| File | What its number is | Source |
|---|---|---|
| RGBE | W/(sr·m²) in each primary **after dividing by the product of every `EXPOSURE` line**; luminance 179 × (0.265 R + 0.670 G + 0.065 B) cd/m²; no line means nothing was changed, **not** that the file is calibrated | read; the last clause derived |
| EXR | linear, 1.0 nominally a full reflector; `whiteLuminance`, when present, is the cd/m² of RGB (1, 1, 1) | account |
| Neither | relative: right up to a factor | derived |

**What the engine must be told** (derived): `scale`, the cd/m² of a pixel of 1, from the file's
`whiteLuminance` or from the scene; or, when neither is known, one illuminance to solve it from:

    scale = E_level / Σ Y_i cosθ_i ω_i        (upper hemisphere, θ from the zenith)

with `Y` a texel's luminance, `ω` its solid angle and `E_level` in lux. If the sun is clipped this
sum lacks it, and the factor is wrong by the sun's whole share; [the sun](#2-the-clipped-sun) is
recovered first or its illuminance is given beside the sky's.

**Why "relative" cannot be left silent** (derived). The exposure rule is counted in lux and below
40 klux gives back only 0.75 of each stop. A sky of 5,000 cd/m² meters 15,708 lux; the same picture
read as 1 cd/m² meters 3.1 lux, 12.3 stops down, and is drawn 12.3 × 0.25 = 3.1 stops darker, while
every lamp in the scene is 5,000 times too bright beside it.

## 2. The clipped sun

**How far it exceeds the picture.** The disc is over five orders of magnitude, seventeen stops,
brighter than the sky and clouds; a shutter alone spans 14 stops, seven exposures with a filter 22
(Stumpfel et al., read; Hold-Geoffroy et al. 2019 also give 22). Derived from the tree's own light:

    Ω = 2π(1 − cos r) = 6.794e-5 sr          r = 4.650e-3 rad (695,700 km at 1 AU)
    L = E / Ω: 94,700 lux → 1.39e9 cd/m²     (turbidity 2, sun at 50°)
               128,000 lux → 1.88e9 cd/m²    (outside the air)
    log2(1.39e9 / 5,000) = 18.1 stops over a 5,000 cd/m² sky; 18.8 over 3,110, the tree's
                           zenith under that same sun

So 17 is low by nearly two stops beside that zenith, nearly right beside one with the sun 70° up (17.4,
the disc's 1.47e9 over 8,490; [how bright a clear sky is overhead](clear-sky-zenith-grounding.md)) and
right beside a bright cloud. The slides' disc, 0.5323° and
46,334 times the radiance of the white card it lights, is π/Ω at that radius (46,344 derived).
The tree has the radius three times over and they agree
([below](#what-the-engine-already-has)); none needs changing.

**What clipping costs** (derived). A camera whose ceiling is about 3 million cd/m², the figure
Safranek and Davis cite for f/22, stops 8.9 stops short of that disc: the clipped disc gives
3e6 × Ω = **204 lux of the 94,700**. A clipped sun is a missing sun, not a dim one.

**The published remedies:**

| Remedy | Input | Reported error | Limits as reported |
|---|---|---|---|
| **Direct capture** through a 3.0 neutral density filter (0.1 %, 10 stops), two apertures (Stumpfel et al.) | seven exposures, about 50 s | none against a meter found; it is the reference the next row is held to | filter not neutral (a 3 × 3 colour matrix undoes it); clouds move; a fisheye's edge varied by 25 % with the light's polarisation (the thesis) |
| **A diffuse ball**: subtract the shading of the unclipped light, solve the disc's intensity a channel by least squares (Debevec 2003; Stumpfel's thesis) | a mirror ball and a white ball of known reflectance (98 %) | average 0.2 to 0.5 %, RMS 1.3 to 2.2 % of the ball's own picture (slides); typically under 5 % RMS (thesis) | light lost round the sun is added to it; partial cloud moves the centroid |
| the same, against direct capture | | the thesis states 3.36, 4.33, 8.23 %; that is difference over **sum**. As ratios the direct sun is **1.070, 1.091, 1.179** of the recovered one, which so falls 6.5, 8.3 and 15.2 % short of it (red, green, blue; derived from its values) | one comparison, two cameras at once |
| **Diffuse strips** in the mirror ball's own frame (Debevec et al. 2012) | one photograph, more samples than lights | none given | regularised when samples are few |
| **A metered illuminance**: raise the pixels over a threshold until the picture's integral meets the meter (the overflow paper's appendix) | the picture and one lux reading | none in what was read | clipped area must be the source's |
| **A sky model** whose sun follows from its sky by turbidity (Hosek and Wilkie, as Zhang et al. describe it) | the unclipped sky | erred towards sunny under cloud | clear skies only |
| **A learned fit** of an independent sun and sky (Zhang et al.) | a clipped picture | a rendered ball and plane, scale-free RMSE 0.15 clear, 0.11 mixed, 0.09 cloudy, on 103 panoramas, the sun put at its true place first | a trained network: outside what this row would build |

**The form the engine can use** (derived from the metered remedy). With the clipped texels replaced
by a disc of Ω at the sun's direction, elevation h:

    E_normal = (E_level − E_rest) / sin h,     L_disc = E_normal / Ω

If the level reading alone is 10 % out, `E_normal` is out by 12 % at a sun of 50° and 20 % at 10°
(turbidity 2: 72.5 and 17.3 klux; 6.3 and 6.6), so a low sun is better given as its own normal
illuminance than solved for.

**The half-float ceiling** (derived). The largest half is 65,504, and the reader rounds a FLOAT
channel to half, infinity from 65,520 up. In plain cd/m² the disc is 14 stops over that: a file
that kept its sun at FLOAT reads back infinite, and one infinite texel makes every harmonic
infinite. A file holds the whole range only if one unit is at least 1.39e9 / 65,504 = 21,300 cd/m²
(28,800 for the disc outside the air). That is for the disc's mean: by the tree's limb darkening its
centre is 1.25 times that in green and 1.32 in blue, so a third more is needed for the picture of
it. Otherwise the sun is stated apart, as an illuminance.

**Whether the reader must change first** (from its code, `foundation/image/src/exr.cpp:253`). A HALF
channel is handed on as stored, a UINT one is refused, and a FLOAT one goes through `half_from_f32`
texel by texel, with no scale taken first and no float handed back. That is its documented behaviour
(`exr.h:30`, held by `exr_tests.cpp:56`), a limit and not a fault. So:

- a HALF file, or any file whose sun is stated apart, needs **no change** first;
- a FLOAT file whose sun is to be read out of the picture, in a unit under 21,300 cd/m², needs the
  reader **changed first**, to hand back floats or to take a scale before it rounds.

Until then an infinite texel after the read may be a good file's real sun, and it cannot be told
from an infinity the file held.

## 3. The sun as a directional light

| Rule | Which texels | Where the light points | Source |
|---|---|---|---|
| A high threshold, texels set to black, all their energy to a 0.53° light | over a threshold **adjusted by hand**; for its frames the brightest cloud's | weighted centroid | Stumpfel et al., read |
| Clipped texels, a unit 0.5323° disc in their place | every clipped texel | centroid | the thesis, read |
| The top 2 percentile of a million rays traced to the sky, a source at most 5° across | by rank | one or more sources | Inanici, read |
| The brightest, or largest saturated, region | not stated | centre of mass; median error 4.59°, **second hand**, for clipped pictures | the two 2019 papers, read |

No source gives a threshold as a ratio to the sky. What was found is that leaving the sun in the
sampled dome makes errors and their variance grow, and that with it taken out a room lit by a
picture of a sky differs from the same room lit by the sky's formula by 6.8 % clear, 8.8 %
intermediate and 1.3 % overcast on average (Inanici, read). Those pictures were made **from** the
formula, so the figures are the extraction's and the sampling's error and not a photograph's.

**What is left.** The published rule leaves black. The loss is small (derived): a hole 5° across is
5.98e-3 sr, and over a 10,000 cd/m² glow that is 60 lux facing it, 0.3 % of a clear sky's 17,300.
It does show in a mirror, so a filled hole matters to the picture and not to the light. Whatever is
done, **the light must be counted once**:

    Σ over the whole picture = Σ over the rest + E_normal × (its direction)

An overcast panorama has no sun, and a rule by rank always finds one. By the ranges
[below](#5-ranges-a-check-can-hold), a region whose E_normal is a small share of the sky's level
light is not a sun; the share is not published.

**Resolution** (derived; texel at the horizon, disc 0.533° across):

| Picture | Texel | Disc across | Disc's area | One texel |
|---|---|---|---|---|
| 1024 × 512 | 0.352° | 1.5 texels | 1.8 texels | 3.8e-5 sr |
| 2048 × 1024 | 0.176° | 3.0 | 7.2 | 9.4e-6 |
| 4096 × 2048 | 0.088° | 6.1 | 29 | 2.4e-6 |
| 8192 × 4096 | 0.044° | 12.1 | 115 | 5.9e-7 |

A texel narrows by the cosine of the elevation, so the disc covers more columns higher up. A
picture made smaller must hold the sum of `L ω` (Hold-Geoffroy et al. 2019 do, read), and the sun
must be found before that, since at 1024 its texels are mostly sky.

## 4. The rest as harmonics, and which way round the picture is

Nine coefficients, orders 0 to 2, each a sum over texels weighted by solid angle and basis, then
the clamped cosine's 3.1416, 2.0944, 0.7854 (Ramamoorthi and Hanrahan, read):

| Light | Average error | Largest error | Source |
|---|---|---|---|
| any physical light | under 3 % | 9 % of the total | read (the average cites Basri and Jacobs 2001) |
| its natural environments | under 1 % | under 5 % | read |
| **a point sun, by angle to it** | 3.1 % of its normal illuminance, over all directions | +6.25 % facing it, −4.0 % at 58°, **+9.4 % at the terminator, +6.25 % facing away** | derived |

The last row is `1/4 + c/2 + (5/32)(3c² − 1) − max(c, 0)`, `c` the cosine to the sun. Its average is
of the error's size (3.07 %; 3.6 % as a root mean square), a little over the 3 % bound of the first
row, whose own source and way of averaging were not read. Under 94.7
klux it lights a surface turned **away** from the sun by 5.9 klux that is not there. So the sun
comes out before the sum. A uniform hemisphere has no order-2 part and is **exact** in nine terms
(derived), which makes it a good test. Zhang et al. and Hold-Geoffroy et al. both say low orders do
not model outdoor light well; that is of the sun and its shadows, not of the rest.

**The solid angle** of a texel in a `W × H` picture, rows at polar angles θ₁ and θ₂ (derived):
`ω = (2π / W)(cos θ₁ − cos θ₂)`, which sums to exactly 4π.

**The mapping**, from the probe group's page (**account**), `u` in [0, 2] across, `v` in [0, 1] down:

| Quantity | Stated |
|---|---|
| direction | `(sin φ sin θ, cos φ, −sin φ cos θ)` with `θ = π(u − 1)`, `φ = πv` |
| up | the top row straight up, the bottom straight down |
| centre column | −z |
| right of centre | +x (derived from the formula) |
| seam | +z, both edges (derived; the page does not say) |

In the engine's world, y up, north −z, east +x, that puts **north at the centre and east to its
right**, unmirrored, with no change (derived). Other files put another axis at the centre, so a
yaw is needed whatever the default is; a yaw of whole texels is a shift of columns. An RGBE file's
usual order is top row first, left to right (`-Y N +X M`), and seven others are legal (read).

## 5. Ranges a check can hold

**The sky.** Zenith luminance over the sky's own horizontal illuminance (Treado et al., a year at
Gaithersburg, hourly means, a 15° field; best fits through zero; read, 1/sr):

| Sky | Sun 20 to 30° | 30 to 50° | over 50° | The standard sky |
|---|---|---|---|---|
| clear | 0.118 | 0.190 | 0.400 | 0.142 to 0.540 |
| partly cloudy | 0.186 | 0.213 | 0.297 | 0.214 to 0.456 |
| overcast | 0.232 | 0.260 | 0.301 | 0.409 |

The last column is the report's table; its text gives the low ends as 0.144 and 0.201. "Clear" is
an extinction coefficient under 0.4 and not a look at the sky: the report suspects white cloud near
the zenith in its two higher-sun sets, and most of its 30 to 50° readings lie under the standard
sky's band though the fit does not. So the clear fits lean high for a blue zenith.

The scan's altitude labels are out of line for the last two rows; the order taken agrees with the
report's conclusion that overcast ran 26 to 44 % below the standard. One sentence of its body says
50 % above instead, against its own table. A uniform sky would read 1/π = 0.318.

| Quantity | Range | Where from |
|---|---|---|
| clear zenith | 1,600 cd/m² (sun 30°), 3,300 (50°), 7,600 (70°) | derived: the fits × the tree's 13.7, 17.3, 19.1 klux |
| the same, the tree's own | 1,760 (30°), 3,110 (50°), 8,490 (70°) at turbidity 2; about 4,950 at 66° and 1.6 | [R525's page](clear-sky-zenith-grounding.md#what-published-skies-give), by the tree's formulas; **within an eighth of the line above** |
| the same, the standard clear sky of low turbidity | 1,760, 3,450, 6,890; 5,150, the same suns and air | the same page, from Darula and Kittler 2002, read there; the turbidity carried over by the tree's beam |
| overcast zenith | 4,200 to 7,400 cd/m² | derived: 0.232 to 0.409 × a measured 17,976 lux |
| mean sky | 2,100 to 12,200 cd/m² | derived: E/π, 6.6 klux (turbidity 2, 10°) to 38.4 (5, 70°) |
| total on the level, measured | 17,976 lux cloudy, 24,757 partly, 34,445 mostly clear, all January; 102,000 clear July | Inanici, read |
| sun, normal, at the ground | 6.4 to 100 klux, sun 10° to 70°, turbidity 5 to 2 | the tree's table |
| ceiling | 128 klux; 132 at the Earth's nearest | the tree's constant; derived (+3.4 %) |
| the disc's mean luminance | 9.4e7 to 1.47e9 cd/m²; at most 1.88e9 | derived, E/Ω; the distance does not move the ceiling, since a nearer sun is as much larger as it is stronger |
| **sun normal over sky level** | **5.2 to 5.9** at turbidity 2, **0.9 to 1.95** at 5, 0 overcast | derived from the tree's table |

The last line is the useful one, because **it holds for a relative picture too**: a visible,
unveiled sun whose light is about a hundredth of its sky's was clipped (the 204 lux
[above](#2-the-clipped-sun) against 17,300). The turbidity here is the number a scene writes, and
[the air drawn for 2 is that of a Linke turbidity of about 3.1](sun-and-sky-on-level-ground.md);
in clearer air, a Linke turbidity of 2.5, that page's level ratios of 8.1 and 9.2 at 50° and 70°
make the sun about **9** times its sky (derived), so a value over 5.9 is a clear day and no fault.
These are the ranges of ordinary days between a 10° and a 70° sun; dusk, night and a painted sky
fall outside them, so they are grounds for a warning and not for a refusal. Only the ceilings, a negative, a
not-a-number and an infinity the file itself held are grounds to refuse; an infinity the reader made
of a FLOAT sun [is not](#2-the-clipped-sun).

## 6. A test of known light

All **derived**. The ball has radius R, is seen from far off (parallel rays) and nothing else is in
the scene; bounce and ground are off. White: Lambertian, albedo ρ. Mirror: reflectance 1; a real
chrome multiplies by its Fresnel at the angle. `n` the normal, `θ` its angle from up, `s` the
direction to the sun, `c = n·s`. Values are luminance.

| Light | Illuminance at `n` | White ball | Mirror ball |
|---|---|---|---|
| **A.** uniform sphere, L | πL | ρL, the same everywhere | L everywhere: it vanishes against the sky |
| **B.** upper half L, lower half black | πL(1 + cos θ)/2 | ρL(1 + cos θ)/2 | L where the reflection points up, else 0 |
| **C.** A plus a disc of radiance S and radius a at `s` | πL + πS sin²a · max(c, 0) | ρL + ρS sin²a · max(c, 0) | L + S inside the disc's reflection, L elsewhere |

S is what the disc adds to the sphere behind it, and is the disc's mean, so a limb-darkened disc of
the same mean lights the ball the same. C holds outside a band of ±a (0.27°) at the terminator, where the disc is partly set. B was checked
by summing 80,000 directions at 0, 45, 90, 135 and 180°, within 0.005 %. In A and B the nine
harmonics are exact, so any error is the code's.

**Two whole-picture checks.** Seen by parallel rays a mirror ball is an equal-area picture of the
whole sphere: a patch Ω fills R²Ω/4 of the image wherever it is. So

- the mirror ball's mean is the mean of the light, `L + E₀/4π` in C, `E₀ = πS sin²a`;
- the white ball's mean in C is `ρ(L + (2/3)(E₀/π)Φ)`, `Φ = (sin α + (π − α) cos α)/π`, `α` the
  angle between sun and viewer: 1 at 0°, 1/π at 90°.

**A worked case C**: L = 5,000 cd/m², E₀ = 94,700 lux, a = 4.650e-3, ρ = 1.

| Quantity | Value | If the sun is left in the harmonics |
|---|---|---|
| S | 1.394e9 cd/m² | |
| in the engine's units (÷ 128,000) | L 0.0390625, E₀ 0.73984 | |
| white, facing the sun | 5,000 + 94,700/π = 35,144 | 37,028 |
| white, at the terminator | 5,000 | 7,826 |
| white, facing away | 5,000 | 6,884 |
| white, mean, sun behind the viewer / at 90° | 25,096 / 11,397 | |
| mirror, mean | 5,000 + 94,700/4π = 12,536 | |
| the disc in the mirror, R = 500 px / 1,000 px | 4.2 / 17 px | |

The last line is why the mirror ball is checked by its mean and by where the disc falls, and not by
the disc's own pixels. Two suns that miss catch two faults: one off every axis catches a mirrored
or turned picture, one near the zenith a missing solid angle.

A comparison picture against the reference path tracer needs the bounce's cache held still until
R500 is mended: `renderer.gi.cache_mib=1024` and `renderer.gi.young_rays=false`.

## What the engine should take

| Name | Value | Unit | Range | Kind | Source |
|---|---|---|---|---|---|
| scale | the file's `whiteLuminance`, else the scene's, else solved from one illuminance | cd/m² a unit | over 0 | meaning by account; order derived | [1](#1-units) |
| a file with none of these | declared relative, never assumed 1 | | | derived | [1](#1-units) |
| the sun's light, given apart | normal illuminance at the ground | lux | 0 to 132,000 | derived | [5](#5-ranges-a-check-can-hold) |
| the disc's radius | the tree's 4.65e-3 | rad | ±1.7 % | read, and in the tree | [2](#2-the-clipped-sun) |
| its solid angle | 6.79e-5 | sr | | derived | [2](#2-the-clipped-sun) |
| the sun's direction | luminance-weighted centroid of the region | | | read | [3](#3-the-sun-as-a-directional-light) |
| the region's threshold | none published as a ratio; the brightest cloud's, by hand | | | **not found** | [3](#3-the-sun-as-a-directional-light) |
| the region's largest extent | 5 | ° across | | read, as a cap on a source | [3](#3-the-sun-as-a-directional-light) |
| smallest picture to find the sun in | 4096 × 2048 (29 texels) | | | areas derived, the choice **guessed** | [3](#3-the-sun-as-a-directional-light) |
| harmonics | 9, after the sun is out | | | read | [4](#4-the-rest-as-harmonics-and-which-way-round-the-picture-is) |
| default orientation | centre −z, right +x, top up, and a yaw | | | account | [4](#4-the-rest-as-harmonics-and-which-way-round-the-picture-is) |
| clipped, probably | sun over sky far under 0.9 with a sharp sun showing | | | bound derived, "far" **guessed** | [5](#5-ranges-a-check-can-hold) |
| refuse | not a number, negative, an infinity the file held; a sun over 132,000 once scaled | lux, the last | | derived; an infinity from a FLOAT channel may be [the reader's](#2-the-clipped-sun) | [5](#5-ranges-a-check-can-hold) |
| the closing test | A, B and C above | | | derived | [6](#6-a-test-of-known-light) |

**What a budget decides, and only a measurement can say.** At 3840 × 2160 and a view 60° across the
middle of the frame is 58 pixels a degree; a 4096-wide picture has 11.4 texels, so a texel is five
pixels wide and the background is soft. It takes 64 MiB at four halves a texel (derived), four times
that at 8192. What to measure: the resolve's and the reflections' time with the panorama against
the computed sky at native 3840 × 2160 under traced primaries and shadows, the bounce on,
reconstruction and accumulation off; and the default path with the switch off, which must not move.

## What the engine already has

Facts, at 2026-12-25.

- **The provider's seam** (`domain/scene_gen/include/domain/scene_gen/sky.h`): `SkyOps` (line 108)
  gives a state, an atmosphere, stars and a glow; none returns a picture or a radiance by direction.
  `SkyState::sun_radius` is 4.65e-3 rad (47). `domain/sky/src/sky_provider.cpp` registers "earth" and
  sets the radius from the day's distance (55).
- **Units** (`domain/gfx/include/domain/gfx/sky.h`): radiance in sun units a steradian, 128,000 lux a
  unit (80); the exposure rule (266 to 295) is in lux ([exposure](../subsystems/renderer.md#exposure)).
- **The disc**: `sky_sun_disc` (`domain/gfx/shaders/sky.slang:531`) spreads the illuminance over Ω with
  limb darkening, so its mean is E/Ω ([its size](../subsystems/renderer.md#the-discs-sizes));
  `k_sun_angular_diameter` is 9.301e-3 (`visibility_resolve.h:1909`).
- **The sun's light is given outside the air** and dimmed by `sky_light_at` (`sky.slang:477`). A
  panorama's sun is already at the ground, so dimming it again would count the air twice.
- **What asks for the sky**: `sky_background` (617) for a pixel nothing covers, disc and all;
  `sky_environment` (633) for an escaped or reflected ray, with **no disc**, so a mirror shows the
  sun only through the light's own highlight; `sky_ambient` (501), nine harmonics. Their callers are
  `visibility_resolve.slang`, `path_trace.slang`, `gi_update.slang`, `hit_shade.slang`,
  `surface_reflect.slang`, `water_eye.slang`, the test's `sky_probe.slang` and, outside `domain/gfx`,
  `systems/volumetrics/shaders/medium.slang` (257, the ambient a medium scatters): eight files where
  the row speaks of three readers, all through those three functions. `sky_light_at` has eight too:
  the same less `surface_reflect.slang`, and `path_trace_wet.slang` (135).
  `domain/gfx/tests/sky_reference.h` mirrors.
- **The harmonics** (`sky_luts.slang`, `sky_frame_main`) are summed each frame from 2,048 directions
  of the **upper** half, and the lower half is a uniform ground of the scene's albedo. One direction
  stands for 3.07e-3 sr, 45 discs, so a sun left in a picture would be hit or missed by chance. A
  panorama has a lower half of its own; which of the two lights a scene is a choice not yet made.
- **The EXR reader** (`foundation/image/src/exr.cpp:181`): single-part scanline, Y or RGB[A], HALF or
  FLOAT rounded to half (256), infinity from 65,520 up (18); `whiteLuminance` is handed on (232), 0 when absent. It drops
  `chromaticities` and `envmap`, so a file in other primaries reads as if it were Rec. 709.
- Nothing in the tree reads RGBE files, and no code maps a latitude-longitude picture.

## What is not known

- **The threshold** that parts sun from sky, as a ratio: every source sets it by hand, by rank or
  not at all. Lalonde and Matthews 2014 and Kider et al. 2014 are the ones to open first.
- **The recovered sun against a meter.** The errors read are against a ball's own picture or another
  camera's; none is against a normal illuminance reading of the same minute.
- **The error of raising clipped pixels** to a metered illuminance: the method was read, its results
  were not (Jakubiec et al. 2016 and its companion).
- **The glow round the sun**: its luminance by angle, which decides what is lost with the region.
- **Clear zenith luminance under a high sun, to better than its sources' spread**. The sky's
  first page gave 1,150 cd/m² for its own sky with the sun 66° up and 1,260 for the standard one, a
  sixth of the 7,600 above; both are about four times low ([R525](clear-sky-zenith-grounding.md)), so
  that gap was the figures' and not the sky's. What is left is smaller. With the sun 70° up at
  turbidity 2 the relations read there run from 4,320 to 7,650 and the tree's sky is at 8,490, which is
  1.23 of the standard clear sky, and 1.39 at turbidity 2.5, an excess that page leaves open; and the
  report's ratios are a year of hourly means sorted by extinction, cloud and all. So a zenith is no
  bound tighter than that.
- **The EXR format's own latitude-longitude axes**, in its own text. Until read, a file's
  orientation is the scene's to state.
- **The probe page's mapping in its own text**: known here by an account of the page.
