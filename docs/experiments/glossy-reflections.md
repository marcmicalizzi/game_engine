# Glossy reflections between a mirror and a matte

Roadmap R456, first stage, drafted 2026-12-23. **Nothing here has been built, run or flown.** The
page holds the sources, the arithmetic and the design; every number on it is worked from the
formulas it names, on no picture and no clock. What the renderer does with it is
[renderer, "Glossy reflections between a mirror and a matte"](../subsystems/renderer.md#glossy-reflections-between-a-mirror-and-a-matte).

**The question.** A surface up to roughness 0.10 reflects the scene through one mirror ray, faded out
by 0.20 ([R71](../subsystems/renderer.md#reflections-on-smooth-surfaces)); past it the surface takes
the average light round it. Satin metal, worn stone, varnished wood and damp paving stand between
0.15 and 0.40. What would one ray a pixel have to be for them to reflect their surroundings, blurred
by their own roughness, with no more rays than that and no grain where nothing has accumulated?

## The tree's own lobe

`brdf.slang` is Cook-Torrance with the GGX distribution, the height-correlated Smith term and
Schlick's Fresnel. A material's roughness r is perceptual: the distribution's width is α = r²
(`brdf_alpha`, floored at r = 0.045). `domain/gfx/tests/brdf_reference.h` pins it in double
precision, and `sampling.slang` already draws from it for the reference path tracer: the visible
normals, their density, and G1. Nothing of either changes for this row.

## How wide the lobe is

At normal incidence there is a closed form, and it follows from the engine's own distribution
(`brdf_d_ggx`), D = α² / (π (cos²θ (α² − 1) + 1)²), θ the normal's angle. Seen head on, a normal is
drawn with the density D cos θ. With t = tan θ, the bracket is cos²θ (α² + t²), and
sin θ cos θ dθ = ½ cos⁴θ d(t²); so the ring at θ holds 2π D cos θ sin θ dθ = α² d(t²) / (α² + t²)²,
and the share of normals inside θ is ξ = t² / (α² + t²). Turned round, **tan θ = α √(ξ / (1 − ξ))**,
which is the sampling equation Walter and others published (2007, equation 35). The reflected
direction turns twice as far as the normal, so the angle from the mirror direction that holds a share
ξ of the lobe is 2 atan(α √(ξ / (1 − ξ))): **2 atan α for half of it**, 2 atan 3α for nine tenths.

Away from the normal the lobe is not round, and it is taken by quadrature: the visible-normal draw
over a 64 × 64 grid of its two numbers, each direction weighted by G2 / G1, no Fresnel term. The angle
from the mirror direction holding half and nine tenths of the reflected energy, in degrees:

| roughness | α | seen at 0° | at 60° | at 80° | closed form at 0° | width per metre of ray |
|---:|---:|---|---|---|---|---:|
| 0.10 | 0.01 | 1.13 / 3.41 | 0.86 / 2.69 | 0.70 / 2.41 | 1.15 / 3.44 | 0.040 m |
| 0.20 | 0.04 | 4.51 / 13.57 | 3.44 / 10.82 | 2.78 / 9.65 | 4.58 / 13.69 | 0.160 m |
| 0.30 | 0.09 | 10.13 / 27.75 | 7.62 / 22.00 | 6.45 / 30.55 | 10.29 / 30.22 | 0.363 m |
| 0.40 | 0.16 | 17.36 / 44.48 | 13.07 / 38.83 | 15.04 / 62.05 | 18.18 / 51.28 | 0.657 m |

The last column is the lobe's width at a distance t, taken as the disc of its half-energy angle at
normal incidence: 2 t tan(2 atan α) = **4 α t / (1 − α²)** (`glossy_lobe_width`). At 0.40 and 80° half
the energy lies further out than at 0.30's proportion says: the surface's horizon cuts the lobe, and
what is left is pushed up from it.

Two readings. The mirror ray's end at 0.20 is a lobe nine degrees across at half its energy, which is
why the fade had to be over by there. And at 0.40 the lobe is a third of a right angle: the ambient,
which is the light over the whole hemisphere, is a fair stand-in a little past it and a poor one well
before.

## The sample

**The draw.** Heitz (2018) draws a normal from the distribution of the *visible* normals,
D_V(h) = G1(v) max(0, v·h) D(h) / v_z: stretch the view by α, draw a point of the half sphere it sees,
unstretch. `sampling.slang`'s `sample_ggx_vndf` is that draw, in this tree since 2026-09-18 for the
reference path tracer and named there after Heitz 2018; how that paper was read then is not recorded.
The resolve calls the same function, and this row changes nothing in it. Dupuy and Benyoub (2023)
reach the same density by a cap of the sphere with less arithmetic; not taken, since two samplers of
one lobe is one to keep in step.

**What it is worth.** The reflected direction l has the density D_V(h) / (4 v·h), and the BSDF's
specular value times l's cosine over that density is **F(v·h) G2(v, l) / G1(v)** (Heitz 2018,
equation 19). G2 ≤ G1, so it never exceeds the Fresnel term and never one: no sample is a firefly by
its own weight. A direction under the surface is worth nothing, and no ray is sent for it. The share
of draws that end there and the mean of G2 / G1 over the lobe, by the same quadrature:

| roughness | mean worth at 0° / 60° / 80° | drawn under the surface at 0° / 60° / 80° |
|---:|---|---|
| 0.10 | 1.0000 / 0.9999 / 0.9991 | 0 / 0 / 0 |
| 0.20 | 1.0000 / 0.9981 / 0.9692 | 0 / 0 / 1.1 % |
| 0.30 | 0.9841 / 0.9713 / 0.9019 | 1.6 % / 1.8 % / 3.0 % |
| 0.40 | 0.9650 / 0.9249 / 0.8693 | 3.1 % / 4.0 % / 4.3 % |

**The estimator, and why its mean is the lobe.** One direction l a frame, worth
F G2 / G1 times the light L(l) that comes along it. Its expectation over the draw is
∫ f_s(v, l) L(l) (n·l) dl, the BSDF's specular lobe integrated over the scene, because the worth *is*
the integrand over the density. The accumulation's mean over its phases is that expectation's
estimate. The resolve multiplies whatever the reflection returns by the pixel's specular share, the
split sum's fit of the lobe's own reflectance, so the sample divides the share out
(`glossy_reflect.slang`, `worth`): the settled picture holds the integral and not the fit's product.

**What it is the mean of.** The accumulation averages frames as they are displayed, through the
display's curve, so a very bright thing seen by one direction in sixteen is dimmed as every bright
edge under it is ([temporal sampling](temporal-sampling.md)). Under the curve's knee the two means
are one, so a comparison with the reference keeps its exposure there.

## The sequence

Two numbers a pixel and a phase (`pixel_sequence.slang`): an additive recurrence,
u_k = frac(u_0 + k a), whose steps a are the powers of 1/g with g the positive root of
g⁵ = g + 1, 1.16730398: the generalisation of the golden ratio to four dimensions (arXiv 1910.07937
states the family; the article it cites was not read). Its phases are the accumulation's, and its
start u_0 is a hash of the pixel and the dimension.

**Four dimensions, taken two at a time**, because a frame has more than one term that settles this
way. The lobe takes dimensions 2 and 3; 0 and 1 are free, for a second term that draws from this
sequence: two terms that draw the same two numbers err together, and the corner of the lobe a cycle
leaves out is the corner of the other's domain it leaves out. A term with numbers of its own shares
none of the lobe's, and is not promised to cover the product with it evenly; where the two are added
in the picture and not multiplied, as a light's shadow and a reflection are at the pixel, each settles
by its own cycle. The lobe has the pair that did better alone: over 48 random starts, the error of a
16-phase cycle's mean direction, in units of α, at normal incidence:

| | r = 0.10 | 0.20 | 0.40 |
|---|---:|---:|---:|
| dimensions 0 and 1 | 1.64 | 1.03 | 0.55 |
| dimensions 2 and 3 (the lobe's) | 1.19 | 0.79 | 0.37 |
| the two-dimensional recurrence | 1.18 | 0.48 | 0.36 |
| independent random numbers | 1.37 | 1.10 | 0.83 |

The first column is large for every set: the distribution's tail is long, and a mean direction is
mostly the few that fall far out. So the draft's cases hold the sample by what is bounded.

### What sixteen directions hold

By the sampler and the sequence as written, in double precision, over a tile of 16 × 16 pixels and 16
phases, for the twelve lobes of the first table: the share of the energy inside the half-energy angle
is between 0.492 and 0.509, and the mean worth within 0.0063 of the quadrature's. One pixel's own
sixteen directions put between 0.25 and 0.75 of the energy there at worst (80°, 0.20), and their mean
worth is within 0.13. `glossy_tests.cpp` holds the tile to 0.02 and 0.01 and the pixel to 0.30 and
0.15; and the estimator over the tile, for a metal under a light that varies over the sphere, to 2 %
of an independent quadrature of the lobe's integral (0.6 % at worst as worked).

**What that leaves on a screen.** A held view settles to a fixed set of sixteen directions a pixel,
different in each pixel, so a rough surface before a sharp contrast keeps a fine fixed grain at the
settled frame. The blend at its default share keeps a nineteenth of one frame's variance. A filter
over neighbours of one surface is the usual answer and is a later stage.

## The band and its ends

| roughness | what the pixel is |
|---|---|
| to 0.10 | the mirror ray, byte for byte the path it takes with the switch off |
| 0.10 to 0.20 | a sample of the lobe narrowed: α times a **spread** rising from 0 to 1, its worth from the mirror's 1 to its own |
| 0.20 to 0.30 | the whole lobe |
| 0.30 to 0.40 | the whole lobe, giving way to the ambient by a weight falling from 1 to 0 |
| past 0.40 | the ambient (rougher is R458's) |

**Where the ends come from.** 0.10 and 0.20 are the mirror's own, R71's. 0.40 is the row's band. 0.30,
where the ambient begins to take over, is the engine's own choice with no source and no measurement
behind it, as are the straight lines between the ends, the middle ray's fall from 1 to 0, and the
form's rule below (a new frame's share of a quarter at most, four phases at least). They are what the
spheres and the turn are drawn to judge.

Each weight is linear between its ends and met at both, so the traced light is continuous in
roughness; a case walks 0 to 0.5 in 5,000 steps and holds every step to the weights' slopes. In the
second row the light is not yet the lobe's integral, since the lobe is narrowed: the switch's one
deliberate error, over a tenth of roughness in which the lobe is under ten degrees across. The other
join would be to begin at the mirror's end with the whole 0.10 lobe, 2.3 degrees across, at once,
which puts a step at 0.10 where a frame before it was a mirror.

**The ambient's part stays under the occlusion map.** R71 adds the traced light past the map, since a
ray has found what the map guesses at. A pixel that is part traced and part ambient gives each its
own rule, or the picture would step at 0.40 wherever a map is under 1. (R71's own fade adds its
ambient part past the map with the rest, and so steps at 0.20 there today; the switch does not touch
it when off. At 0.10, where the mirror's rule meets the band's, the two differ only where the
reflected share stands within its floor's own fade, 1/256 to 2/256, and there by at most 1/256 of the
ambient.) With R458's switch on, a pixel past 0.40 takes the light along its lobe with the map's opening
in it, so the ambient's part of a pixel in the band is that light and not the ambient under the map.

## A frame with no history

A first frame, a cut, what a turn uncovers, and every frame with the accumulation off: one direction
of a wide lobe there is bare grain, which the row rules out. **Decided: one ray down the middle of
the lobe**, with no random number in it, given a share of the light and the ambient the rest
(`glossy_middle_weight`). It needs no history and draws the same frame twice.

Three things make it stand for a lobe rather than a mirror:

- **the hit's texture is read at the lobe's width** there, 4 α t / (1 − α²) on top of the pixel's own,
  so a pattern blurs as the lobe blurs it;
- **its weight falls with roughness**, 1 at 0.10 to 0 at 0.40, because the outlines it reflects stay
  sharp whatever the texture does;
- **a hit whose lobe is no wider than one cell of the bounce's cache keeps its whole weight**: near
  contact the lobe sees one cell's light, which is the light the hit is shaded with. The cell's size
  is the cache's own at that distance from the eye; with no cache the term is 0.

**What the row proposed, and what stands in its way.** The candidate was to read the hit's radiance
from the cache's cells *at the lobe's width*, as a prefiltered store. The cells do not hold that. They
hold the light *arriving* at a surface, by the way it faces and as a ratio to the open sky's, not the
light leaving it: neither the hit's colour nor its sunlight is in them, which are most of what a
reflection shows. And their widths follow the distance from the eye: a sample is added to its own level
there and the three coarser, so a hit's arriving light can be read up to eight of its cells wide and
no wider, whatever the lobe is. What the candidate needs is a store of outgoing light at widths the lobe
chooses: a stage of its own if the comparison below says the middle ray is not enough. A published form
of the idea (Stachowiak and Uludag 2015, seen; nothing here is taken from it) reads a pyramid of last
frame's *screen* at a level chosen from roughness and hit distance; what is off the screen is not in
it, and the tree's rays exist for what is off the screen.

**The other candidate is today's ambient**, which costs nothing and has neither error nor detail. It
is `renderer.reflect.glossy=0` on the same frame.

**How the two are to be compared, before either is kept.** On the row of spheres
(`glossy_reflect_tests.cpp` writes it) and on one real scene with damp paving and one with satin
metal: with the accumulation off, `renderer.reflect.glossy` at 0, 3 and 2 (ambient, middle, sample),
and the reference path tracer at 1024 samples. For each sphere, the mean absolute difference from the
reference; the middle is kept if it is the nearer of the two in the band and no sphere shows a sharp
outline that the reference does not, judged by eye beside it. Then the turn: a held second, a turn of
90 degrees a second for half a second, a held second, with the accumulation on, and the frames of the
turn's end side by side for the ambient's form and the middle's: what is judged there is the change as
a pixel goes from no history to one.

## When a sample is drawn

`gfx::glossy_frame_flags` decides for the frame and `glossy_tracked` for the pixel. A sample needs all
of: the engine's own accumulation, its share at a quarter or less, four phases or more, a view drawn
pixel for pixel, motion written before the resolve; as many frames in the accumulation's picture as
make a new frame's share the settled one (ten at the default), a count that starts again after a
reset and after a debug view, which the accumulation does not draw; and, for the pixel, that
last frame drew the same instance within a pixel of where the motion says this surface was. Else the
middle. The plain-mean mode is drawn sampled from its first frame, since nobody sees a cycle before
its end.

**A known fault of this stage: the change is a step in brightness, not only in form.** With w the
band's traced share of the pixel, m the middle's weight and E the reflected light as a multiple of the
ambient, the middle draws 1 − w m + w m E of the ambient's share. A sample draws 1 − w + w k E, where
k is what a sample is worth on average: 1 mixed by the spread (a half at 0.15, whole from 0.20) towards
the lobe's own reflectance over the split sum's fit of it. For a metal of F0 0.6 seen head on,
reflecting light five times its ambient:

| roughness | w | m | k | middle | samples' mean | step |
|---:|---:|---:|---:|---:|---:|---:|
| 0.15 | 1 | 0.833 | 1 + 0.5 × (0.600 / 0.552 − 1) = 1.043 | 0.167 + 4.167 = 4.33 | 5.22 | +20 % |
| 0.35 | 0.5 | 0.167 | 0.590 / 0.486 = 1.214 | 0.917 + 0.417 = 1.33 | 0.5 + 3.03 = 3.53 | **+165 %** |

The samples are the right ones; the middle is dim because it gives most of the light back to the
ambient. The blend eases the step in at a tenth a frame, so about two thirds of it has come ten frames
later. It happens at the tenth frame after a cut or a reset, over the whole picture at once, and pixel
by pixel behind a turn's edge. Under light equal to the ambient only k is left, 4 % and 11 %. The
turn's comparison above is where it is to be judged, and a default waits for it. (Worked from the
engine's formulas; k by a 64 × 64 quadrature of the draw. No picture was made.)

`glossy_tests.cpp` holds the two steps by name, "known fault: samples come in brighter than the middle
they replace", so that whoever mends them finds it red and takes this paragraph out with it. It works
from the weights, the spread and the draw in the double-precision mirror. A mend made only where
`glossy_reflect.slang` puts `part` and `worth` together leaves it green: change the case with it.

**The accumulation's light witnesses turn it off.** Both (`renderer.reconstruction.light_follow` and
`light_moments`, off by default) take a pixel whose light changed over a still surface for one whose
history is stale, and a sampled pixel's light changes every frame.

The pixel's test is coarser than the accumulation's own, which also reads depth and clips colour. Where
they disagree the pixel shows one frame's sample at a share above the settled one. How often is a
count to take on a walk.

## The judge

The reference path tracer samples this lobe already (`path_trace.slang`, the same `sample_ggx_vndf`),
at every roughness, so nothing of it changes. The row of spheres, 0.05 to 0.45, is drawn settled (the
accumulation's `mean`) with the switch off and on and compared with the reference sphere by sphere;
inside the band the switch has to bring each one nearer. The case prints the ten figures. What is left
between them will be the hit's shading, as R71's comparison found: the hit takes one light, the sky's
harmonics or the cache's cell, where the reference follows another bounce.

## The cost, to be measured

One ray a pixel of every material whose roughness can fall under 0.40, where today only those under
0.20 trace, and a hit shaded for each. **The row's own risk is the count of pixels**, not the ray: a
wet street is most of a frame. No figure is claimed.

The figure to take: native 3840 × 2160, traced primaries and shadows, the bounce on, **the
accumulation and every reconstruction off**, `renderer.reflect.glossy=2` so that the changing ray is
drawn at every pixel of the band every frame, against `=0` with a load of its own, a quiet machine,
five runs a side, alternating. On the glass street, on the row's wet or satin scenes, and on the
forest, whose materials say whether a scene with none pays anything. `surface_reflect_rays` in each
frame record gives the rays; the resolve's own time divided by the difference is the ray's cost. Then
`=3`, whose rays leave alike and so return faster: the difference is what the lobe costs in
coherence. The size of the resolve's two largest modules, off and on, is stated beside it.

## What the default needs

The spheres' ten figures on two cards; the middle against the ambient as above; the cost; pictures of
one wet and one metal scene, held and turning, beside photographs of the same materials; and the
owner's word. Then a filter over neighbours, if the settled grain shows.

## Sources

All read on 2026-12-23, each as its line says. The first two are PDFs, read as text from the files the
fetch tool saved; nothing of either file was executed. Formulas are taken from the papers' text and
written in this tree's own words; no listing was copied, and none was read.

- E. Heitz, "Sampling the GGX Distribution of Visible Normals", *Journal of Computer Graphics
  Techniques* 7(4), 2018: the paper's own text, from the copy the fetch tool saved: pages 1 to 4 and
  the appendix on the estimator; the listing's pages not read. Its licence, as read on its last
  page: CC BY-ND 3.0, in words Creative Commons Attribution, No Derivatives, version 3.0. Taken from
  it, exactly: the distribution of visible normals D_V, and the weight F G2 / G1, its equation 19. Both
  are written here as formulas, explained in this tree's own words; this row brings no text, figure,
  table or listing of the paper into the tree.
- B. Walter, S. Marschner, H. Li, K. Torrance, "Microfacet Models for Refraction through Rough
  Surfaces", *Eurographics Symposium on Rendering* 2007: the paper's own text, from the copy the fetch
  tool saved, a university's: the GGX distribution, its G1 and its sampling (equations 33 to 36). The
  copy read states no terms. Equation 35, the one used here, is also derived above from the engine's
  own distribution.
- J. Dupuy, A. Benyoub, "Sampling Visible GGX Normals with Spherical Caps", arXiv 2306.05044, 2023:
  its page's own text through the fetch tool, prose and mathematics. No licence on the page read; its
  abstract page links CC BY 4.0. Nothing taken.
- T. Stachowiak, Y. Uludag, "Stochastic Screen-Space Reflections", course slides, 2015: seen, as a
  transcript of the slides through the fetch tool. No terms stated. Nothing taken: no formula, figure
  or number here is theirs, and the lobe's width at a hit is this page's own, from the distribution.
- arXiv 1910.07937: the paper's full text through the fetch tool, in arXiv's own HTML rendering of it,
  not its abstract page and not a PDF; for the additive recurrence in d dimensions and its constant.
  Its terms, from its abstract page: arXiv's non-exclusive distribution licence 1.0. The constant pins
  nothing by that reading: `glossy_tests.cpp` holds it to its equation, g⁵ = g + 1.

Not read, and nothing here rests on them: the article the recurrence comes from (its site did not
answer); E. Heitz, "Understanding the Masking-Shadowing Function in Microfacet-Based BRDFs", 2014 (the
archive refused automated reading); and the 2021 *JCGT* paper on ray cones (too large to fetch).
