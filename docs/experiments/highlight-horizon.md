# A rough metal in shade: the horizon in its highlight

Roadmap R539, stages 1a and 1b (2026-12-28). **Read, derived and summed; the overlap widened by two ramps
chosen; built into the resolve behind a setting that is off, its cases green on a card, no picture judged.** A sum of
the engine's own lobe and three closed forms, with three treatments of the rough end and three forms that
know the surface's F0, are in `domain/gfx/tests`. Their case prints how far each form is from the sum, and
[the form the resolve draws](#the-form-chosen) is taken from those tables. How the shader has it is
[the form in single precision](#the-form-in-single-precision).

## The question

A proof of concept's report of 2026-12-27 has metals of roughness about 0.2 to 0.6 looking flat in
shade. By reading, that is what the resolve draws. Past roughness 0.20 no ray is traced (R71), and the
highlight is the lobe's reflectance times the ambient gathered round the **normal**, a cosine lobe's
view of the sky and the ground. A sphere so lit shows one soft ramp from top to bottom, at every
roughness and from every side. A real satin sphere shows a horizon, soft but there, and it moves with
the eye.

R458 ([the page](highlight-occlusion.md), on main and off) turns the gathering towards the reflected
view. The horizon then stands in the right place and is still as soft as a cosine lobe makes it.

What is wanted is the share S of the lobe that falls above the world's horizon. With the sky one
radiance and the ground another, the light returned is exactly

E · (ground + (sky − ground) · S),

E being the lobe's directional albedo, which the renderer has already. So over two flat halves
everything but S is known, and S is a function of the roughness, the view, the normal and up.

## What is known

Each finding is restated from the source named, by its number in the [table](#sources). Whether it was
measured against instruments, computed from the model or judged by eye is said where it matters.

**The split.** Splitting the sum into the light seen through the lobe and the lobe's response to a white
surrounding is exact under constant light (3). Storing the first part by one direction, as if the
normal, the view and the mirror were one, is the worse of its two approximations, and it loses the long
reflections of grazing views (3; 14 and 12 say so too). None of the three gives a number: pictures were
judged. A horizon in shade is a surrounding that is anything but constant across the lobe.

**The energy.** A lobe with no shadowing and no Fresnel returns all of a uniform surrounding, at every
angle (5, derived). With shadowing GGX loses about 60 % at full roughness (2, computed). For this
engine's own lobe the figures are in [the tree](brdf-energy-grounding.md): 0.996 at roughness 0.25 face
on and 0.89 at n·v 0.1; 0.916 and 0.894 at roughness 0.5.

**Where the lobe looks.** The change of variable from half vector to light grows as the light leaves the
view, which is a main cause of a highlight's peak leaning to grazing, in the model and on real surfaces
(6). The mean of the lobe times the cosine leans the other way, to the normal, because the cosine and
the surface's plane both take from the grazing side. The two agree: one is a peak, the other a mean.

**How wide it is.** A cone fitted to a lobe for occlusion (4) opens by an angle, from its axis, whose
cosine is 0.01 to the power α²/2. Against GGX's own quantiles, doubled from half vector to light (derived here):

| Roughness | Half the lobe, degrees | Nine tenths | The fitted cone |
|---:|---:|---:|---:|
| 0.2 | 4.6 | 13.7 | 4.9 |
| 0.3 | 10.3 | 30.2 | 11.0 |
| 0.4 | 18.2 | 51.3 | 19.5 |
| 0.5 | 28.1 | 73.7 | 30.0 |
| 0.6 | 39.6 | 94.4 | 42.1 |

So the fitted cone is about the lobe's median, and nine tenths of the lobe reaches nearly three times as
wide at the smooth end: a cone cannot carry it. All of these are for a view along the normal. From any
other the lobe is not round, and a published round one is said by its authors to err at oblique views
(7).

**A horizon split is a published idea**, for two other lobes (11, derived). A matte surface under half a
sphere of constant light takes half of one plus the cosine between its normal and the half's middle; the
same law is the standard one for a tilted solar panel (17). A Phong lobe takes a share that depends on
its mirror's angle to that middle and on its exponent, and steepens to a step as the exponent grows. Its
author notes that the lobe is not cut at the surface's own plane there. The same report has Lambert's
rule for the light of a polygon, a sum over its edges. **For GGX no table or fit was found.**

**Low-order harmonics will not do it.** A round lobe multiplies each band of the light by a constant (9,
10), so R458's page was wrong to say a narrower lobe needs a second set: it needs other constants. But
the order needed goes as one over the lobe's width (9). Taking α for the width that is 25 at roughness
0.2, 11 at 0.3 and 3 at 0.6, and the engine keeps 2, which is enough from about 0.7 (derived here). Cut
short, a narrow lobe's series rings: under a sky of 1 over nothing, bands 0 to 2 give 1.25 overhead and
−0.25 below (derived here). Work of 2025 that fits the light's logarithm to avoid that asks 33
coefficients a colour from roughness 0.25 up (12, from its slides).

**Metals.** Schlick's reflectance averaged with the cosine is F0 + (1 − F0) / 21 (1, derived), and for
copper or gold that is so near F0 that the two look alike (2, judged). So S can be found with no Fresnel
in it for a metal, away from grazing views. For a dielectric it cannot: Fresnel drags the lobe to the
horizon ([measured on this lobe](highlight-occlusion.md#what-the-forms-are-worth)). Light that bounces
again among the facets is R386's: under 1 % of a white metal at roughness 0.25 face on, 9 % at 0.5. It
scales the light, and gives a flat sphere no horizon.

**Darkening by what stands near.** Scaling a highlight by the diffuse light here over the diffuse light
in the open is known to leak at low and middling roughness, most at silhouettes, and one author's remedy
is a soft bound tuned by eye (16, an opinion from production). The bounce's ratio at the normal, by
which R458 and this row scale the sky along the lobe, is that treatment. A satin sphere beside a wall is
to be looked at before any default is discussed.

## Derived here

Everything in this section was derived for this row, and what the forms are worth against the engine's
lobe is in [the table](#the-table); no picture has been drawn with one. α is the roughness squared, N
the normal, V the view, R its mirror, U up; v = N·V, a = N·U, y = R·U, s = √(1 − v²).

**The lobe near its mirror.** Lean the half vector by small slopes, dx in the view's plane and dy across
it. The light turns by 2 dx at a right angle to R in that plane, and by 2v dy across it. GGX's slopes
are a cosine lobe's stretched by α, so to first order the reflected lobe is a **cosine lobe about R,
stretched by 2α in the plane and 2αv across it**: five times as long as wide at n·v 0.2. Linear
transforms of a cosine lobe are a published family (18, its abstract read), and what a half space does
to one is derived here. A linear map takes a half space to a half space, so the family's share of one is
the cosine lobe's own, half of one plus a cosine.

**S.** g² = 4 (a² + v² − 2avy) is four times the squared length of U seen across those two axes, the
second shortened by v. Then S = ½ (1 + y / √(y² + α² g²)). It is exact for the stretched cosine lobe, and
for GGX as α goes to 0, and ½ wherever the mirror meets the horizon.

**What S leaves out** is the surface's own plane: it counts the part of the lobe under it as though it
saw the world. A level floor can send no light from under the horizon, so its share is 1. S gives 0.98
at roughness 0.3 and 0.81 at 0.6, at n·v 0.5, and 0.74 and 0.57 at n·v 0.1. Two mends:

- **a guess**, S′ = (S − (1 − Sn)(1 − a) / 2) / Sn, held to 0 to 1, with Sn the same S for the normal in
  the place of up: of the part under the surface, the share over the horizon is taken to be a cosine
  lobe's about −N. Exact for a surface facing up or down. In between it can be far out and even leave its
  range: at roughness 0.6, n·v 0.1, a wall and up 120 degrees round from the eye it is 1.37 before it is
  held (arithmetic), where the lobe summed is 0.75 and the next form says 0.99. The clamp hides that, so
  the guess is **refused**, and stays in the table to show it. Its blend, below, is refused with it: it
  carries the same clamped value, 1 − α of it;
- **the overlap**, the stretched cosine lobe over both planes at once, exactly. Undo the stretch and it is
  a plain cosine lobe over the wedge two planes cut from a half sphere: Lambert's rule over three great
  circles. Three arc tangents, two square roots for the planes' normals and one for a determinant. Where
  two of the planes are one, the arcs' angles mean nothing, and the case is answered before them: a level
  surface, a mirror pointing straight up or down, a view along the normal.

Sn is itself first order. At a view along the normal it is 1, where GGX's slopes put α² / (1 + α²) of the
half vectors past the plane: 11 % at roughness 0.6.

**The rough end.** At α = 1 the lobe has no direction ([R458's page](highlight-occlusion.md#the-forms)),
and what is asked is the matte half of one plus a. Three ways there:

- **a blend by α** from the narrow form to R458's, a cosine lobe about D = normalize(lerp(R, N, α)). It
  works for all three narrow forms, and brings in α of R458's softness on the way;
- **one form widened**: S about D in place of R, with a half width of 2α / (1 + α) in place of 2α. It
  comes out as ½ (1 + a) only when the view's cosine too is replaced, by N·D: with that left, the lobe
  stays squeezed across the view at every n·v under 1. It has no plane of the surface's, so a level floor
  is short of 1 between the ends;
- **the overlap widened** the same way: the overlap about D, with N·D and D·U for v and y and the same
  half width. At α = 1 the surface's plane is the lobe's own and cuts nothing off, which leaves ½ (1 + a);
  on a level floor D·U is N·D, the two horizons are one plane, and the share is 1 at every α. So it is
  exact at roughness 1, and on a level floor and a ceiling at every roughness, and elsewhere no more derived
  than the form before it.

**Neither widened form is exact at the smooth end.** The axis leans from the mirror by about αs and the
lobe's half width is 2α, so the two shrink together and the horizon's edge stays displaced by a fixed share
of the lobe, however smooth the surface. With the mirror on the horizon both go to ½ (1 + a / √(5a² + 4v²))
where the lobe goes to a half. What the case prints there, at n·v 0.5, tilt 30, azimuth 0:

| Roughness | The lobe summed | The overlap | S widened | The overlap widened |
|---:|---:|---:|---:|---:|
| 0.05 | 0.502 | 0.500 | 0.699 | 0.699 |
| 0.2 | 0.528 | 0.502 | 0.709 | 0.711 |
| 0.3 | 0.564 | 0.512 | 0.722 | 0.732 |

The horizon's edge on a satin metal is what this row is for, so these count beside the means below.
The first two forms that follow have the fault as far as they widen; the third is made to lose it at the
smooth end.

**The surface's F0.** Schlick's reflectance is a straight line in F0, so the lobe's sum is F0 times a
scale plus a bias: the scale is the lobe weighed by 1 − (1 − v·h)⁵ and the bias by (1 − v·h)⁵, whose
lobe leans to grazing. The sky share of the whole is then the two lobes' shares, weighed by what each
returns. Three forms know it, all between the overlap and the overlap widened:

- **the width by F0**: the α that leans the axis and holds the width down is scaled, by nothing up to F0
  0.04 and by one at F0 1, on a straight line between. One evaluation, for one F0: a coloured metal has
  three. Exact ends in F0, a choice between them;
- **the Fresnel split**: the overlap widened for the scale's lobe and the overlap for the bias's, weighed
  by F0 times the scale and by the bias. Two evaluations, for any number of F0s. The resolve has the two
  weights already: its ambient highlight is F0 times a fitted scale plus a fitted bias (`brdf_env_fit`).
  The fit's bias falls under zero at the rough end, to −0.0024, where it is held at zero and the split is
  the overlap widened. With no scale it is the overlap; at F0 1 it is **not** the overlap widened, since
  a white metal's sum has the bias in it as well. With neither weight, at F0 0 where the bias is held at
  zero, it is nothing over nothing: the form is **not defined** there, and nothing guards it;
- **the overlap widened by two ramps**: the α that widens is scaled by the product of two. One is in F0, 0
  up to 0.04, 1 from 0.2, straight between. The other is 4α held to 1, so it is whole from roughness 0.5.
  With either at 0 the form is the overlap and with both at 1 the overlap widened. The second ramp is for
  the horizon's edge: the lean then falls as α², faster than the lobe narrows, and with the mirror on the
  horizon the share goes to a half as α does. One evaluation, by the largest channel's F0, serves all three
  channels of a coloured surface.

## What the sum is, and what the case holds

`highlight_horizon_reference.h` sums the engine's lobe, by the visibility and Fresnel of
`brdf_reference.h`, over 256 heights and 128 azimuths of the half vector, a **full** turn since up need
not lie in the view's plane, and drops what falls under the surface. It gives the light returned of any
two radiances and the share from above the horizon. The one case (`highlight_horizon_tests.cpp`, no
device) walks roughness 0.2 to 1, n·v 0.05 to 1, the normal from facing up to facing down by 15 degrees,
and up at 0, 60, 120 and 180 degrees round from the eye. It holds what follows from the derivations, and
in its last two points what was chosen and what that costs:

- facing up the share is 1 and facing down 0, at every roughness and view;
- the whole is the lobe's directional albedo by [R386's integral](brdf-energy-fit.md);
- the sum made with a surface's own F0 in every sample, six of them from 0.04 to 1, is F0 times the scale
  plus the bias, whole and over every horizon, to the rounding of its 32,768 terms (3e-11 of the white lobe
  allowed, 7e-15 found);
- the three forms that know F0 are what they are made of at their ends, and the resolve's two weights
  are its own reflectance where the fit's bias is over zero, which is all but 10 of the 64 pairs of a
  roughness and a view (at those only the bias is checked, held at zero as the resolve holds it);
- the one by two ramps is a half with the mirror on the horizon as α goes to 0, and across each end of a
  ramp it moves, **at the points walked**, by no more than the ramp does (0.86 of the ramp's step at the
  most in F0, 0.39 in α). Those are the slopes on this grid, and **off it the slope has no bound**: across
  the lower end of the ramp in F0, at roughness 1 with up to the side of the view, it is about 0.2 / n·v of
  the ramp's own, 2.0 at n·v 0.1, 4.1 at 0.05 and 41 at 0.005 (arithmetic, apart from the case). The plain
  overlap's own slope grows so there, and the summed lobe's does not. For any n·v over 0 the change still
  shrinks with the step taken across the end, so the form has a kink there and never a step;
- the sum agrees with itself at 512 by 256 within a bound added up from the samples at the horizons, and
  an allowance across the azimuths of one over their number for each grid, which is argued in the case and
  not proved;
- S and the overlap are the stretched cosine lobe's, summed separately; each treatment reaches its rough
  end, and the three forms with the surface's plane in them that are not blended have a level floor's 1 and
  a ceiling's 0. Nothing in it holds a widened form at the smooth end, where it is not exact;
- the form by two ramps has the constants [chosen](#the-form-chosen), 0.04 and 0.2 in F0 and 0.25 in α, by
  literals, and takes a colour by its largest channel;
- it costs what the page says, to 0.0005, as facts and as no rule's pass or fail: 0.0147 and 0.0096 behind
  the overlap widened over roughness 0.8 and 1 at F0 0.08 and 0.12, and nearer than the plain overlap in
  both; and at the horizon's edge +0.0279 and +0.0995 at F0 1, roughness 0.3 and 0.5, and +0.1432 at F0
  0.2, roughness 0.5.

## The table

What the case printed on 2026-12-27 (about 3 s in msvc-debug; Clang and GCC print the same digits): each
form less the sum, over 2,944 points, for a metal of F0 1 but in the last two columns. A place is
roughness, n·v, tilt and azimuth in degrees. The mean is of the error's size.

| Form | Largest | Where | Mean | Largest, 0.2 to 0.6 | Where | Mean, 0.2 to 0.6 | A level floor's share, the worst | Where: roughness, n·v | Largest, F0 0.04 | Mean, F0 0.04 |
|---|---|---|---|---|---|---|---|---|---|---|
| the normal's cosine lobe (today) | -0.898 | 0.20, 0.20, 150, 180 | 0.185 | -0.898 | 0.20, 0.20, 150, 180 | 0.233 | 1.000 | everywhere | +0.925 | 0.231 |
| R458's direction | +0.454 | 0.20, 0.05, 180, 0 | 0.113 | +0.454 | 0.20, 0.05, 180, 0 | 0.141 | 0.546 | 0.20, 0.05 | +0.454 | 0.131 |
| S | +0.549 | 0.50, 0.05, 165, 180 | 0.112 | +0.549 | 0.50, 0.05, 165, 180 | 0.073 | 0.513 | 1.00, 0.05 | -0.487 | 0.071 |
| refused: S, the surface's horizon guessed | +0.602 | 1.00, 0.20, 105, 180 | 0.083 | -0.497 | 0.60, 0.05, 60, 60 | 0.054 | 1.000 | everywhere | -0.431 | 0.038 |
| the overlap | +0.496 | 1.00, 0.05, 90, 180 | 0.065 | +0.345 | 0.40, 0.05, 165, 180 | 0.045 | 1.000 | everywhere | +0.306 | 0.027 |
| S to R458 by alpha | +0.502 | 0.40, 0.05, 165, 120 | 0.064 | +0.502 | 0.40, 0.05, 165, 120 | 0.065 | 0.582 | 0.50, 0.05 | -0.418 | 0.045 |
| refused: S guessed, to R458 by alpha | +0.353 | 0.50, 0.05, 135, 120 | 0.049 | +0.353 | 0.50, 0.05, 135, 120 | 0.047 | 0.914 | 0.60, 0.05 | +0.401 | 0.028 |
| the overlap to R458 by alpha | +0.329 | 0.40, 0.05, 165, 180 | 0.043 | +0.329 | 0.40, 0.05, 165, 180 | 0.042 | 0.914 | 0.60, 0.05 | +0.401 | 0.031 |
| S widened about R458's direction | -0.290 | 0.40, 0.05, 30, 0 | 0.038 | -0.290 | 0.40, 0.05, 30, 0 | 0.039 | 0.829 | 0.40, 0.05 | +0.401 | 0.040 |
| the overlap widened about R458's direction | -0.262 | 0.40, 0.05, 30, 0 | 0.034 | -0.262 | 0.40, 0.05, 30, 0 | 0.033 | 1.000 | everywhere | +0.401 | 0.042 |

The sum itself moved by at most 0.0043 of the share between 256 by 128 and 512 by 256, where the bound at
its largest is 0.030, so the last digit of an error is not to be read. S and the overlap are within 0.0022
of the stretched cosine lobe they are derived for, summed: what the table shows is that lobe's distance
from GGX and nothing of their algebra's.

- For a metal the overlap widened has the least error in every column of this table, and a level floor's
  1. Eight of the ten forms are furthest out at n·v 0.05, a view three degrees off the surface.
- For F0 0.04 the order is another: the overlap alone is the nearest (0.027 in the mean) and the widened
  forms are no nearer than 0.040. Schlick's rise weighs the lobe to its grazing side, which none of the
  ten forms knows ([which form fits which part](#which-form-fits-which-part)).
- Today's form is out by 0.90 at the worst and 0.23 in the mean over roughness 0.2 to 0.6, and R458's
  direction by 0.45 and 0.14.

### Which form fits which part

The forms with a level floor's 1, each against the scale's lobe alone and the bias's alone, over the same
points. The bias is next to nothing face on at a small roughness, and its share there is worth as little,
so the last two columns weigh every point by what the part returns. The very last keeps the sign, and is
over the tilts under 90 degrees alone: what a form gives the sky too much of there it gives the ground at
the opposite up, so over all of them the signs cancel.

| Form | Part | Largest | Where | Mean | Mean, weighed | Signed, weighed, tilt under 90 |
|---|---|---|---|---|---|---|
| the normal's cosine lobe (today) | scale | -0.885 | 0.20, 0.20, 150, 180 | 0.176 | 0.177 | +0.035 |
| the normal's cosine lobe (today) | bias | +0.928 | 0.20, 0.10, 30, 0 | 0.327 | 0.410 | +0.240 |
| refused: S, the surface's horizon guessed | scale | +0.615 | 1.00, 0.20, 105, 180 | 0.093 | 0.085 | -0.039 |
| refused: S, the surface's horizon guessed | bias | +0.864 | 0.20, 0.95, 60, 0 | 0.101 | 0.016 | +0.002 |
| the overlap | scale | +0.516 | 1.00, 0.05, 90, 180 | 0.075 | 0.068 | -0.028 |
| the overlap | bias | +0.864 | 0.20, 0.95, 60, 0 | 0.113 | 0.020 | +0.013 |
| the overlap widened about R458's direction | scale | -0.396 | 0.30, 0.05, 15, 0 | 0.041 | 0.038 | +0.004 |
| the overlap widened about R458's direction | bias | +0.874 | 0.25, 0.95, 60, 0 | 0.160 | 0.042 | +0.040 |

So the overlap widened is the scale's form and, of the forms that are not refused, the plain overlap the
bias's. That is why the order turns between a metal and a dielectric: the widened form keeps 0.040 too much
of the bias's lobe for the sky where the surface faces above the side, and 0.004 of the scale's. The plain
overlap is out the other way on the scale, −0.028, and by +0.013 on the bias.

### At four F0s, and by roughness

The forms that can be chosen, those that keep a level floor whole and are not refused, with today's beside
them, over the same points at each F0; the mean over roughness 0.2 to 0.6 is given in its two halves too.
The split is there twice: with the lobe's own two sums for its weights, which leaves only the forms' error,
and with the resolve's fit, which is what a pixel would get. Every one of them has a level floor's 1
everywhere. The case prints all fourteen forms, at six F0s. This table, the parts' above it, the horizon's
edge and the tables of the next section are as MSVC printed them; Clang and GCC have not run the case since
they were added.

| F0 | Form | Largest | Where | Mean | Largest, 0.2 to 0.6 | Where | Mean, 0.2 to 0.6 | Mean, 0.2 to 0.3 | Mean, 0.4 to 0.6 |
|---|---|---|---|---|---|---|---|---|---|
| 0.04 | today | +0.925 | 0.20, 0.10, 30, 0 | 0.231 | +0.925 | 0.20, 0.10, 30, 0 | 0.274 | 0.309 | 0.238 |
| 0.04 | the overlap | +0.306 | 1.00, 0.05, 90, 120 | 0.027 | -0.163 | 0.30, 0.05, 15, 60 | 0.012 | 0.005 | 0.018 |
| 0.04 | the overlap widened | +0.401 | 1.00, 0.05, 45, 0 | 0.042 | -0.320 | 0.50, 0.35, 150, 180 | 0.031 | 0.016 | 0.046 |
| 0.04 | the width by F0 | +0.306 | 1.00, 0.05, 90, 120 | 0.027 | -0.163 | 0.30, 0.05, 15, 60 | 0.012 | 0.005 | 0.018 |
| 0.04 | the split, the lobe's weights | +0.262 | 1.00, 0.05, 45, 0 | 0.028 | +0.198 | 0.40, 0.50, 30, 0 | 0.020 | 0.010 | 0.030 |
| 0.04 | the split, the resolve's weights | +0.401 | 1.00, 0.05, 45, 0 | 0.031 | +0.193 | 0.40, 0.50, 30, 0 | 0.019 | 0.010 | 0.029 |
| 0.2 | today | +0.916 | 0.20, 0.10, 30, 0 | 0.203 | +0.916 | 0.20, 0.10, 30, 0 | 0.252 | 0.302 | 0.202 |
| 0.2 | the overlap | +0.435 | 1.00, 0.05, 90, 120 | 0.046 | -0.210 | 0.30, 0.05, 15, 60 | 0.027 | 0.008 | 0.045 |
| 0.2 | the overlap widened | +0.201 | 0.25, 0.50, 30, 0 | 0.029 | +0.201 | 0.25, 0.50, 30, 0 | 0.025 | 0.014 | 0.036 |
| 0.2 | the width by F0 | +0.365 | 1.00, 0.05, 90, 180 | 0.042 | -0.190 | 0.30, 0.05, 15, 60 | 0.024 | 0.008 | 0.041 |
| 0.2 | the split, the lobe's weights | +0.170 | 0.20, 0.70, 45, 0 | 0.027 | +0.170 | 0.20, 0.70, 45, 0 | 0.024 | 0.012 | 0.036 |
| 0.2 | the split, the resolve's weights | +0.172 | 1.00, 0.05, 45, 0 | 0.028 | -0.169 | 0.30, 0.05, 15, 60 | 0.024 | 0.012 | 0.035 |
| 0.5 | today | -0.905 | 0.20, 0.20, 150, 180 | 0.191 | -0.905 | 0.20, 0.20, 150, 180 | 0.240 | 0.296 | 0.184 |
| 0.5 | the overlap | +0.478 | 1.00, 0.05, 90, 180 | 0.058 | -0.281 | 0.60, 0.05, 45, 0 | 0.038 | 0.015 | 0.062 |
| 0.5 | the overlap widened | -0.201 | 0.50, 0.05, 45, 0 | 0.031 | -0.201 | 0.50, 0.05, 45, 0 | 0.029 | 0.016 | 0.042 |
| 0.5 | the width by F0 | -0.279 | 0.80, 0.05, 90, 0 | 0.044 | -0.263 | 0.60, 0.05, 45, 0 | 0.032 | 0.013 | 0.051 |
| 0.5 | the split, the lobe's weights | -0.212 | 0.50, 0.05, 45, 0 | 0.032 | -0.212 | 0.50, 0.05, 45, 0 | 0.030 | 0.016 | 0.044 |
| 0.5 | the split, the resolve's weights | -0.212 | 0.50, 0.05, 45, 0 | 0.032 | -0.212 | 0.50, 0.05, 45, 0 | 0.030 | 0.016 | 0.045 |
| 1 | today | -0.898 | 0.20, 0.20, 150, 180 | 0.185 | -0.898 | 0.20, 0.20, 150, 180 | 0.233 | 0.291 | 0.175 |
| 1 | the overlap | +0.496 | 1.00, 0.05, 90, 180 | 0.065 | +0.345 | 0.40, 0.05, 165, 180 | 0.045 | 0.019 | 0.071 |
| 1 | the overlap widened | -0.262 | 0.40, 0.05, 30, 0 | 0.034 | -0.262 | 0.40, 0.05, 30, 0 | 0.033 | 0.019 | 0.048 |
| 1 | the width by F0 | -0.262 | 0.40, 0.05, 30, 0 | 0.034 | -0.262 | 0.40, 0.05, 30, 0 | 0.033 | 0.019 | 0.048 |
| 1 | the split, the lobe's weights | -0.271 | 0.40, 0.05, 30, 0 | 0.035 | -0.271 | 0.40, 0.05, 30, 0 | 0.034 | 0.019 | 0.050 |
| 1 | the split, the resolve's weights | -0.271 | 0.40, 0.05, 30, 0 | 0.035 | -0.271 | 0.40, 0.05, 30, 0 | 0.035 | 0.019 | 0.050 |

- **The order turns with the roughness as well as with F0.** Of the two overlaps, at 0.2
  to 0.3 the plain one is the nearer or level at every F0; at 0.4 to 0.6 it is the nearer at F0 0.04, and at
  0.08 and 0.12 [below](#the-form-chosen), and the widened one from F0 0.2 up.
- **The split is the steadiest and the best at no F0 but 0.2.** It is within 0.004 of the better overlap's
  mean at every F0, and at 0.04 over roughness 0.2 to 0.6 it is behind the plain overlap, 0.020 against
  0.012, though each of its parts has the form that fits it best. There the plain overlap's errors on the
  two parts, 0.0145 and 0.0127 of the whole in the mean, take from each other and leave 0.0115; the split's,
  0.0126 and 0.0127, do not, and leave 0.0199 (arithmetic, apart from the case).
- **The resolve's weights cost the split little**, but at roughness 1 under a grazing view, where the fit's
  bias is held at zero and the dielectric gets the widened form whole (+0.401).
- **The width by F0 widens too late.** From 0.2 up the widened form is already the nearer one, and a
  straight line to 1 has given it a sixth of its widening there: 0.042 in the mean against 0.029.

What each costs, by reading, to a pixel that has the three cosines and the lobe's reflectance:

- today's: an addition and a multiplication;
- the overlap: three arc tangents, three square roots, five divisions;
- the overlap widened: that, with one root and three divisions more for the leaned axis and the width;
- the width by F0: as the overlap widened, and four plain operations more. For **one** F0: a coloured
  metal's three channels take three evaluations, or one F0 to stand for them;
- the Fresnel split: both overlaps, so six arc tangents, seven roots and fourteen divisions: five, eight, and
  one by the sum of the two weighed parts, which each further F0 of a colour has again. The two weights are
  in the resolve already;
- the two ramps: as the overlap widened, and about ten plain operations more, once for any colour.

### The form chosen

**The form stage 1b builds is the overlap widened by two ramps** (2026-12-27), with the ramps as they were
printed. It was the last form tried, and a criterion was set before it was printed. It was to be the form if
it kept both of these, and the plain overlap if it failed either; the ramps were not to be moved to
pass, and none has been:

1. at each of six F0s its mean, and its means over roughness 0.2 to 0.3, over 0.4 to 0.6 and over 0.8 and 1,
   are each no more than 0.003 behind the nearer of the two overlaps there;
2. with the mirror on the horizon, F0 1, it is within 0.03 of the sum at roughness 0.05, 0.2 and 0.3.

**It fails the first in two of its 24 places**: over roughness 0.8 and 1, at F0 0.08 by 0.0147 and at 0.12
by 0.0096. The F0 ramp is a quarter and a half up there, and at a rough surface the widened form is already
the nearer one. It keeps the second: its worst is +0.0279 of the 0.03, at roughness 0.3.

**So by the rule as set the plain overlap was the form, and that clause is withdrawn**, because the print
shows it naming the worse of the two by the criterion's own measure. The comparison stands as printed:

- in every one of the 24 places the two ramps are nearer the sum than the plain overlap or level with it to
  the third decimal (at the most 0.0003 behind, over roughness 0.2 to 0.3 at F0 0.08). The plain overlap
  fails the first part itself, by up to 0.088, at F0 1 over roughness 0.8 and 1. The first part weighs a form
  against the better of the two overlaps, and a rule whose fallback is nowhere nearer, by more than that,
  than the form it refuses does not choose a form;
- by the mean over all the points, the two ramps are level with or nearer than **both** overlaps at every one
  of the six F0s;
- the second part, the horizon's edge on a metal up to roughness 0.3, they keep.

| F0 | Form | Largest | Where | Mean | Mean, 0.2 to 0.3 | Mean, 0.4 to 0.6 | Mean, 0.8 and 1 |
|---|---|---|---|---|---|---|---|
| 0.04 | the overlap | +0.306 | 1.00, 0.05, 90, 120 | 0.027 | 0.005 | 0.018 | 0.073 |
| 0.04 | the overlap widened | +0.401 | 1.00, 0.05, 45, 0 | 0.042 | 0.016 | 0.046 | 0.074 |
| 0.04 | widened by two ramps | +0.306 | 1.00, 0.05, 90, 120 | 0.027 | 0.005 | 0.018 | 0.073 |
| 0.08 | the overlap | +0.371 | 1.00, 0.05, 90, 120 | 0.032 | 0.005 | 0.024 | 0.085 |
| 0.08 | the overlap widened | +0.286 | 1.00, 0.05, 45, 0 | 0.034 | 0.014 | 0.039 | 0.054 |
| 0.08 | widened by two ramps | -0.276 | 1.00, 0.10, 105, 0 | 0.027 | 0.005 | 0.021 | **0.069** |
| 0.12 | the overlap | +0.403 | 1.00, 0.05, 90, 120 | 0.038 | 0.006 | 0.033 | 0.094 |
| 0.12 | the overlap widened | +0.230 | 0.40, 0.35, 45, 60 | 0.031 | 0.014 | 0.036 | 0.047 |
| 0.12 | widened by two ramps | +0.206 | 1.00, 0.05, 60, 180 | 0.026 | 0.006 | 0.026 | **0.056** |
| 0.2 | the overlap | +0.435 | 1.00, 0.05, 90, 120 | 0.046 | 0.008 | 0.045 | 0.105 |
| 0.2 | the overlap widened | +0.201 | 0.25, 0.50, 30, 0 | 0.029 | 0.014 | 0.036 | 0.040 |
| 0.2 | widened by two ramps | +0.172 | 1.00, 0.05, 45, 0 | 0.026 | 0.008 | 0.034 | 0.040 |
| 0.5 | the overlap | +0.478 | 1.00, 0.05, 90, 180 | 0.058 | 0.015 | 0.062 | 0.118 |
| 0.5 | the overlap widened | -0.201 | 0.50, 0.05, 45, 0 | 0.031 | 0.016 | 0.042 | 0.036 |
| 0.5 | widened by two ramps | -0.215 | 0.30, 0.05, 15, 60 | 0.029 | 0.013 | 0.042 | 0.036 |
| 1 | the overlap | +0.496 | 1.00, 0.05, 90, 180 | 0.065 | 0.019 | 0.071 | 0.123 |
| 1 | the overlap widened | -0.262 | 0.40, 0.05, 30, 0 | 0.034 | 0.019 | 0.048 | 0.035 |
| 1 | widened by two ramps | -0.287 | 0.30, 0.05, 15, 0 | 0.033 | 0.017 | 0.048 | 0.035 |

All three have a level floor's 1 everywhere. One share for a coloured metal, of F0 0.95, 0.64 and 0.54, by
its largest channel through the two ramps, against each channel's own sum:

| F0 | Largest | Where | Mean | Mean, 0.2 to 0.3 | Mean, 0.4 to 0.6 | Mean, 0.8 and 1 |
|---|---|---|---|---|---|---|
| 0.95 | -0.282 | 0.30, 0.05, 15, 0 | 0.033 | 0.017 | 0.048 | 0.035 |
| 0.64 | -0.242 | 0.40, 0.05, 30, 0 | 0.031 | 0.014 | 0.044 | 0.035 |
| 0.54 | -0.224 | 0.40, 0.05, 30, 0 | 0.030 | 0.013 | 0.042 | 0.036 |

The horizon's edge, the mirror on it, n·v 0.5, tilt 30, azimuth 0:

| F0 | Roughness | The lobe summed | The overlap | Less the sum | The overlap widened | By two ramps | Less the sum |
|---|---|---|---|---|---|---|---|
| 1 | 0.05 | 0.5021 | 0.5000 | -0.0021 | 0.6993 | 0.5022 | +0.0000 |
| 1 | 0.2 | 0.5283 | 0.5024 | -0.0260 | 0.7114 | 0.5373 | +0.0090 |
| 1 | 0.3 | 0.5640 | 0.5116 | -0.0524 | 0.7315 | 0.5919 | +0.0279 |
| 1 | 0.4 | 0.6217 | 0.5334 | -0.0883 | 0.7605 | 0.6785 | +0.0568 |
| 1 | 0.5 | 0.6940 | 0.5695 | -0.1245 | 0.7934 | 0.7934 | +0.0995 |
| 0.2 | 0.05 | 0.5009 | 0.5000 | -0.0009 | 0.6993 | 0.5022 | +0.0012 |
| 0.2 | 0.2 | 0.5114 | 0.5024 | -0.0090 | 0.7114 | 0.5373 | +0.0260 |
| 0.2 | 0.3 | 0.5324 | 0.5116 | -0.0208 | 0.7315 | 0.5919 | +0.0595 |
| 0.2 | 0.4 | 0.5800 | 0.5334 | -0.0466 | 0.7605 | 0.6785 | +0.0985 |
| 0.2 | 0.5 | 0.6503 | 0.5695 | -0.0808 | 0.7934 | 0.7934 | +0.1432 |

What it costs:

- **A rough surface between a dielectric and a metal**, where the widened form is the nearer: over roughness
  0.8 and 1 the mean error is 0.069 at F0 0.08, where the widened form has 0.054 and the plain overlap
  0.085, and 0.056 at F0 0.12, where they have 0.047 and 0.094. If pictures show that band wrong, the lever
  is the lower end of the ramp in F0, and it is moved only with pictures. Lowering it widens F0 0.04 as well,
  where the plain overlap is the nearer in every mean printed; and the width by F0 starts at the same
  constant, so the ramp needs one of its own first.
- **The horizon's edge on a rough metal is too bright** under a sky brighter than the ground: at the table's
  view by 0.057 of the way from ground to sky at roughness 0.4, and by 0.100 at 0.5, where the form is the
  widened one. The plain overlap is too dark there, by 0.052, 0.088 and 0.125 at roughness 0.3, 0.4 and 0.5.
- **At F0 0.2 the edge is worse, and the plain overlap is the nearer there at all five roughnesses.** The
  form is too bright by 0.0595 at roughness 0.3, over the 0.03 that the second part allows at F0 1, by
  0.0985 at 0.4 and by 0.1432 at 0.5, its largest error in the edge's table; the plain overlap is too dark
  by 0.0208, 0.0466 and 0.0808. The second part asks at F0 1 alone, where the form is the nearer at all
  five. **So the choice rests on the means**, where the form is nearer than the plain overlap or level with
  it to the third decimal in 24 places of 24, and not on the edge.
- Two constants chosen by hand, the ramps' ends, and the ten or so operations they take; the plain overlap
  has neither.

**What it decides.** The form goes into the resolve as value 2 of the constant 458
(`renderer.ambient.highlight` at `horizon`), behind that setting and **off by default**, at
the primary surface alone, with the sky read along the lobe. Pictures decide whether it is ever on: none
has been judged, stage 1b is not built with GCC yet, and the tables that choose it are MSVC's alone, not yet
printed by GCC or Clang. A traced hit and a clear coat follow it. A ray
carried further for metals is R71's glossy stage. In single precision the form needs care beside this
double, near a level floor above all: there the two horizons are nearly one plane, and the arc tangents'
arguments are differences of nearly equal numbers. **The reference's closed form is not to be copied into
single precision as it stands**: with every step rounded, at n·v 0.999 and F0 0.2 or over, it is out by
0.045 near a level ceiling (roughness 0.5, tilt 179.9, azimuth 120) and by 0.11 near a level floor
(roughness 0.8, tilt 0.3, azimuth 0). All of this is arithmetic, apart from the case, whose tilts go by 15
degrees and cannot see it:

- with no guard on its differences the worst error found is 1.00, and with guards at 1e-6 or at 1e-12 it is
  0.116 (roughness 0.8, n·v 0.999, 0.005 radians from level), so a guard is no mend;
- the same function arranged by the two planes' components, its guards scaled by the planes' lengths, holds
  within 6e-7 at roughness 0.2 and over and within 4.5e-6 at 0.045, for three arc tangents, four roots and
  six divisions with the frame it is asked in;
- a single-precision twin is held to the double within 2e-6 at roughness 0.2 and over and 1e-5 below, and
  not nearer level than 0.003 degrees, where the double reference is itself out by up to 2.8e-5 (n·v 0.9999).

### The form in single precision

Stage 1b, written 2026-12-27, built with MSVC and Clang, its cases with no device green on both, 2026-12-28;
the cases that draw green on a card, msvc-debug, 2026-12-29. The shader is `domain/gfx/shaders/highlight_horizon.slang` and its twin on the CPU
`domain/gfx/include/domain/gfx/highlight_horizon.h`, the same operations in the same order.

**What it is asked in.** Five numbers of the surface (`HighlightHorizonFrame`): n·v; the length of the view
along the surface; and the world's up by its height over the surface, along the tangent towards the eye,
and across. The tangent is the view less its part along the normal, **taken off twice**, and its length is
measured: with the eye close to the normal, what one pass leaves along the normal can be as large as the
tangent itself, and the root of 1 less n·v squared is mostly rounding. With the eye on the normal to the bit
any direction along the surface serves, and the one under up is taken.

**The two planes as vectors.** With the lobe's axis tilted from the mirror by the ramps, and its stretch
undone, the world's horizon and the surface's own plane have the normals P = (px, py, pz) and
Q = (qx, 0, qz), the axis their z. The part of a cosine lobe above both is three arcs, each times the height
of its plane's normal: the rim's arc, the world's by pz / |P| and the surface's by qz / |Q|, over π times
(1 + qz / |Q|), the lobe's share above the surface alone. The arcs are arc tangents of two arguments in the
components of P and Q. What goes to nothing as the planes meet is one expression, pz·qx − qz·px, and it is
made once and used by both arcs that need it, so the two keep the same error and it leaves their sum.

**The guards are weighed.** Two places have no arc to take: P along the lobe's axis, and P along Q. Each is
a test that a squared sine is at or under 1e-14, **with the squared lengths of the vectors in it on the
other side**. The second needs both lengths. A lobe of alpha 4e-8 seen along the surface has a Q as short as
its alpha, and with |Q|² left out planes a right angle apart pass for one and the answer is 1 for 0. Past the
guards the answer is 1 or 0 by the side the axis is on: all sky with the two normals one way, none with them
opposed. So a level floor is all sky and a level ceiling all ground, exactly.

**What holds it.** `highlight_horizon_twin_tests.cpp`, with no device, against the double: 28 points with
their figures, the table's grid at six F0s with n·v 0.999 beside it, tilts to 0.003 degrees from level, up
along the mirror, both ends of both ramps, both ends of alpha, level both ways, and the frame made from a
normal, a view and up. The bars are the ones above, and the worst errors found (msvc-debug, 2026-12-28) are
1.5e-6 at the 28 points, 4.8e-7 over the grid's 22,464, 2.2e-7 over 12,096 by tilts near level, 2.1e-7 over
5,184 along the mirror, 1.6e-7 over 126 frames made from vectors, and none exactly level. At 0.003 degrees
either side of level the answer is within 2.6e-4 of the level one. With |Q|² off both sides of the second
guard the case of the guards is red by 1, twice, and no other is.

`highlight_horizon_resolve_tests.cpp`, for a card: the resolve to 2 of 255 of the reference on a wall that
reflects the horizon and on a floor that must not, and its bytes at 0 the ones of a pipeline that names no
constant. Three cases, each with its premises worked out first with no device. On a card on 2026-12-29 all
three were green, at worst 1 of 255 from the references, and each was red under a fault put into the shader:

- *Under the stand-in's sky.* The choice moves the wall's smooth metal by up to 80 of 255 from `off` and 68
  from `along_lobe`, the floor's by 0 and 29; a map moves the rough metal by at least 7 and 30.
- *With half, three quarters and a quarter of the three channels let through by the bounce's cache.* A
  resolve that left that gain out would be out by at least 25 on the wall and 57 on the floor, on every
  metal without a map.
- *Under a frame's sky*, a table made up for the case with its ground, its harmonics and a night. On the wall
  the lobe looks under the horizon at 209 of 423 points. The horizon's picture is up to 47 from `off` and 46
  from `along_lobe` there, 43 and 39 on the floor; at least 15 and 42 from the stand-in's two colours; up to 9
  from one with no night. The table's half under the horizon holds a loud light, there to show a wrong read of
  the table itself: up to 146 on the wall. That is no fault the resolve could have. Its read of the sky gives
  the frame's ground under level, so one that did not lift the lobe would show that ground, which no premise
  measures. The references read none of the loud light: made a hundred times louder, it changes none of their
  answers by a bit. With it in the two rows just over the table's own horizon too, which look a little under
  level, 1,045 of the wall's 6,345 answers took a share.

`wet_reference_scene_tests.cpp` in `systems/water` has the film's: under a whole film of water the switch
from `off` to `horizon` must change no pixel, and on the same ground with no film it must move the highlight
the way the references say. It is drawn at midsummer's midnight at 60 degrees north, the sun 6.6 degrees under
the horizon ahead of the eye. Under the stand-in's sky it would show nothing: every reflection off level
ground is sky, and that sky is one radiance, the ambient's own. At the twilight what a wrong exchange would
leave is at least 0.0071 of a filmed pixel's blue, over 3,970 pixels, where half floats could hide 0.001.
With no film the wet sand is rough and its lobe stands high, where this sky is darker in blue than the light
about the normal, so blue goes down at most pixels and up at the far ones, whose lobe is the lowest. A sum
over the ground would cancel, so the check counts each pixel in the direction the references move it.
It was green on a card on 2026-12-29, none of the 3,970 filmed pixels changed, and red with R540's mend taken
out of the shader.

**What it costs in code** (msvc-debug's SPIR-V, before and after), whether the setting is on or not. Three
modules were measured: `visibility_resolve_rt_water_terrain_stochastic` 8,565,236 to 8,591,052 bytes,
`visibility_resolve_rt_water_terrain` 8,150,256 to 8,167,456 and `visibility_resolve_water_terrain_march`
6,608,136 to 6,625,336, 0.3, 0.2 and 0.3 per cent; the family's others were not. The compiles' peaks went from
2,832 to 2,832 MiB, 2,620 to 2,640 and 1,478 to 1,510, the last still under the 1,536 at which a compile takes
the shader pool.

**The light it mixes.** The ground is the frame's one radiance for the lower half, and the sky one radiance
over the whole lobe: the frame's sky table read along R458's direction, or at the horizon under that
direction where it looks down, since a lobe that dips below the horizon still has its upper part just above
it. A sky much brighter at one height than another inside a wide lobe is not resolved by one read. Both are
scaled by what the scene let through at the normal, and an occlusion map takes the share of the lobe that
[R458's form](highlight-occlusion.md) says a crease hides.

**Under an occlusion map the two shares are multiplied**, as if the crease hid sky and ground alike, and
that is accepted as an approximation. Let S be the horizon's share and H the share of the lobe the crease
hides. Where it hides only ground the light should be less by H · ground and is less by
H · (S · sky + (1 − S) · ground): **too dark**, by H · S of the sky's light less the ground's. Where it hides
only sky it is **too bright**, by H · (1 − S) of the same. The crease cannot hide more ground than the
1 − S there is, nor more sky than S, so either error is at most S(1 − S), a quarter of the sky's light less
the ground's, and that only with the lobe cut in half by the horizon. It is exact on a level floor, whose S
is 1 and which has no ground to hide. Taking the one extreme or the other by the side of the horizon the
lobe leans to would cost a few operations, and was not done: no sum of the lobe under a crease and a horizon
at once stands behind it yet.

**The two ramps are the whole answer to roughness.** The design ended with one step more, a blend by α of
this light towards R458's own read along the lobe. Stage 1a had weighed that [blend](#derived-here) against
the ramps and chosen the ramps, so it is not in the form. On top of them it would soften the horizon a
second time, and it puts ground light back on a level floor: up to 0.086 of the ground, at roughness 0.6
and n·v 0.05 (computed, 2026-12-27), where the row closes on a floor that shows none.

**What that leaves at roughness 1 under a frame's sky.** The lobe has no direction there and what is meant is
the cosine mean over the upper half. What is taken is one read of the sky, along R458's direction, which is
the normal by then, lifted to the horizon where it looks down: for its sky a level floor has the zenith's
light alone, a wall the horizon band's, and a surface turned to the sun the glow whole. Under a sky of one
radiance there is no difference from F0 0.2 up. Blending the sky's side alone towards a wider read would
keep a level floor whole. It is a later look, to be weighed with pictures, and is not built.

**What is owed**: the build with GCC; the tables as Clang and GCC print them; the cost; and the
pictures.

## Not found

- A published table or fit of GGX's returned light under a bright upper and a dark lower half.
- The published correction of the lobe's direction, said to be in course notes of 2014, which could not be
  had; and any number for the split's error by angle and roughness.
- How well a transformed cosine fits GGX, and how its authors treat the horizon: the paper could not be
  opened, only its abstract.
- A bound on a highlight by the diffuse light near it that was fitted and not tuned by eye.

## Sources

Read 2026-12-27. Findings are restated and cited; no listing was followed, and no table, figure or
formula as set was copied. "Passages" means the text was searched and the parts named were read.

| | Source | Read | Terms stated |
|---:|---|---|---|
| 1 | C. J. Fdez-Agüera, "A Multiple-Scattering Microfacet Model for Real-Time Image-based Lighting", JCGT 8(1), 2019 | whole | CC BY-ND 3.0 |
| 2 | E. Turquin, "Practical multiple scattering compensation for microfacet models", 2019 | whole | none stated |
| 3 | B. Karis, notes of the SIGGRAPH course "Physically Based Shading in Theory and Practice", 2013 | the specular model and the section on image-based lighting | none stated in what was read |
| 4 | J. Jiménez, X. Wu, A. Pesce, A. Jarabo, "Practical Realtime Strategies for Accurate Indirect Occlusion", technical memo, 2016 | the part on specular occlusion, the results, the appendix on cones | a copyright line on its figures, no licence |
| 5 | E. Heitz, "Understanding the Masking-Shadowing Function in Microfacet-Based BRDFs", JCGT 3(2), 2014 | passages: normalization, GGX's slopes and their marginal | CC BY-ND 3.0 |
| 6 | B. Walter, S. Marschner, H. Li, K. Torrance, "Microfacet Models for Refraction through Rough Surfaces", EGSR 2007 | passages: the reflection's change of variable, GGX, its sampling | a Eurographics copyright line |
| 7 | J. Wang, P. Ren, M. Gong, J. Snyder, B. Guo, "All-Frequency Rendering of Dynamic, Spatially-Varying Reflectance", SIGGRAPH Asia 2009 | passages: lobes for reflectance, the warp | ACM's notice, personal or classroom use |
| 9 | R. Ramamoorthi, P. Hanrahan, "Frequency Space Environment Map Rendering", SIGGRAPH 2002 | passages: the order needed, the analytic lobes | none stated on its page |
| 10 | C. Han, B. Sun, R. Ramamoorthi, E. Grinspun, "Frequency Domain Normal Map Filtering", SIGGRAPH 2007 | passages: the harmonic method and a lobe's coefficients | none seen in the passages |
| 11 | J. Snyder, "Area Light Sources for Real-Time Graphics", technical report MSR-TR-96-11, 1996 | the introduction and the parts on hemispherical and polygonal light; not its listings | none seen |
| 12 | A. Silvennoinen, P.-P. Sloan, M. Iwanicki, D. Nowrouzezahrai, "Spherical Harmonic Exponentials for Efficient Glossy Reflections", HPG 2025 | **the talk's slides, whole; not the paper** | none stated |
| 14 | R. Guy, M. Agopian, a renderer's published design document, undated; the authors' names not checked on the page | its parts on lighting and occlusion, **through a tool's account and not the page's own words** | none seen on the page |
| 16 | An essay on occluding cube maps, signed c0de517e, 2023 | through a tool's account; one author's opinion | none stated |
| 17 | Sandia National Laboratories, the modelling guide's page on isotropic sky diffuse light, undated | through a tool's account | none seen |
| 18 | E. Heitz, J. Dupuy, S. Hill, D. Neubelt, "Real-Time Polygonal-Light Shading with Linearly Transformed Cosines", SIGGRAPH 2016 | **the abstract only** | none stated |

Read as well, and nothing above rests on them: J. Křivánek and M. Colbert, EGSR 2008 (8), passages on the
level of a filtered map a sample reads; A. Keller and others, arXiv:1705.01263, 2017 (13), its appendix on
lifting a mirror direction over the surface; and an undated essay on the split sum (15), through a tool's
account.
