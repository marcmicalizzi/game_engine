# A long fixture is one light: the line light's grounding and a staged design

Roadmap R333 (2026-12-08; the Toronto proof of concept's gap G-T79). **Read and derived, nothing
built, run on a device or measured**: this page has what was read and how far, the forms a line
or tube light is shaded and shadowed by, where each fails, the design staged as rows with what
each stage would cost a pixel as an estimate and what would measure it, and what the design makes
of the stations that asked for it. The rules that follow it go on the renderer's page when the
first stage lands ([renderer](../subsystems/renderer.md#lamps) has the lamp as it is today, and
[lights by reach](lights-by-reach.md) the grid and the cap it builds on).

## The question

A lamp is a point or a spot (`engine.scene.Lamp` version 2, R86 and R239). A subway station's
light comes from long continuous fixtures — platform-length strips, coffered concourse runs — so
the Toronto proof of concept lights each station with a point lamp every 20 m of platform, one or
two a concourse, underpass and link, capped at 24 a station: **154 lamps over eight stations**, of
the 256 a scene may name, with emissive fixtures drawn between them that light nothing; and the
city's night scene, whose street lights fill the room, gives up 154 of them for stations nobody
sees from the street (its `GAPS.md`, G-T79). The room's half of the gap is R249's
([more lamps than the room](lights-by-reach.md#more-lamps-than-the-room)) and is not repeated here.
This page asks what one light a fixture would be: what it is physically, how its diffuse and
specular light are integrated at a pixel, how it is shadowed by rays, how the light grid finds
its cells, and what the reference, the cases and the path tracer need.

## What was read

**How far each source was read.** The fetch tool turns a page into text and answers through a
small model, so "read" below means the whole page passed through that tool and its account was
read; a PDF arrives as bytes and is **not read**; a summary on somebody else's page is
**secondary**. No number below comes from a source that was not read, and none from code before
its licence was read.

| Source | Read how | Licence | What it says that matters here |
|---|---|---|---|
| Heitz and Hill, "Real-Time Line- and Disk-Light Shading with Linearly Transformed Cosines", SIGGRAPH 2017 course (slides on the second author's site) | **Not read** (the slides are a PDF; the Unity blog posts that described the talk answer 404 at both addresses tried) | — | Through the search engine's abstract only: the polygon method (below) extended to line and disk lights, "a good approximation for thin emitting cylinders". |
| The same authors' demo code, `webgl/shaders/ltc/ltc_line.fs` in the repository `selfshadow/ltc_code` | **Read through the fetch tool's account of it** (the tool's model described every function; the source text itself was not seen), with the lines of `I_ltc_line` and `main`'s `Minv` quoted verbatim in a second fetch: `vec3 ortho = normalize(cross(p1, p2));`, `float w =  1.0 / length(inverse(transpose(Minv)) * ortho);`, `vec3 p1o = Minv * p1;`, `vec3 p2o = Minv * p2;`, `return w * I_diffuse;` | BSD two-clause (the `LICENSE` file through the tool's account; the tool would not quote it whole): its conditions keep the copyright notice and the licence's text with the source and in a binary's documentation; beside them it **requests** a citation of Heitz, Dupuy, Hill and Neubelt 2016 | **The line light is a Lambertian cylinder in its thin limit.** The diffuse term is the clamped cosine integrated over the segment in closed form, `I_diffuse_line(p1, p2)`: both ends below the horizon give 0; an end below is moved along the segment to the horizon; with `wt` the segment's direction, `l1`, `l2` the ends' parameters along it, `po` the shading point's foot on the line and `d = |po|`, `I = [(Fpo(d,l2) − Fpo(d,l1))·po.z + (Fwt(d,l2) − Fwt(d,l1))·wt.z] / π`, `Fpo(d,l) = l/(d(d²+l²)) + atan(l/d)/d²`, `Fwt(d,l) = l²/(d(d²+l²))`. The specular term transforms both ends by the LTC's inverse matrix, takes the same diffuse integral, and multiplies by a **width factor**, the quoted `1.0 / length(inverse(transpose(Minv)) * ortho)` with `ortho = normalize(cross(p1, p2))` taken from the ends **before** the transform: since `Minv` is `M⁻¹`, `inverse(transpose(Minv))` is `Mᵀ`, so the factor is **`1/‖Mᵀ n‖`, `n` the unit normal of the plane through the shading point and the untransformed segment** — how the transform stretches the thin strip's width. The cylinder's radius `R` multiplies the line integral; the two end caps are optional disks; the sum is clamped to 1. A numerical cylinder (20 angles × 100 steps) and numerical disks are the reference beside it. |
| The same repository's fitting program, `fit/fitLTC.cpp` | **Read through the fetch tool's account of it** (the source text itself was not seen; nothing of it quoted verbatim) | As above | The tables: **64 × 64** cells, roughness `a/63` with α = roughness² (floored at 1e-5) on one axis and `x = t/63`, cos θ = 1 − x² (θ capped at 1.57 rad) on the other ("parameterised by sqrt(1 − cos θ)", a comment the account quoted); per cell a Nelder–Mead fit of three matrix entries (m11, m22, m13) minimising the cubed difference between the BRDF and the LTC, sampled from both with a multiple-importance weight, 32 × 32 stratified samples; two four-channel tables out: four entries of the inverse matrix normalised by its middle entry, and the lobe's **norm**, a **Fresnel** share, an unused channel and a sphere-clipping term. **Resting on the account alone, and not entering the design**: an iteration limit of 100 (the minimiser's own file was not read, so which of its arguments is the limit is not known), the Fresnel share as the Schlick (1 − v·h)⁵ term averaged, and the cells at θ = 0 seeded from the rougher neighbour. The BRDF fitted is `BrdfGGX` from a file not read, so which masking term the published tables carry is **not known here**. |
| Heitz, Dupuy, Hill and Neubelt, "Real-Time Polygonal-Light Shading with Linearly Transformed Cosines", SIGGRAPH 2016, the first author's project page | **Read through the fetch tool, whole**: a link hub; **the paper not read** (a document host's viewer) | — | A clamped cosine transformed linearly to take GGX's roughness, anisotropy and skew; "not perfect" but recovers the lobe's main features; no accuracy, failure or timing figures on the page. |
| Peters, "BRDF Importance Sampling for Linear Lights", Computer Graphics Forum 40(8), HPG 2021, the author's page | **Read through the fetch tool, whole**: the abstract and links; **the paper not read** (PDF only) | Code on GitHub; **its licence not read** | Linear lights are "infinitesimally thin cylinders"; sampled in proportion to projected solid angle by inverse-function sampling that converges in two iterations, or to an LTC, combined by MIS; low variance at two samples a pixel outside penumbrae. Nothing taken: the path tracer's form below is the plain one. |
| pbrt, fourth edition, "Cylinders" (pbr-book.org) | **Read through the fetch tool, whole** | — | A cylinder is sampled uniformly by area (height and angle uniform, pdf 1/area, area `(zMax − zMin)·radius·phiMax`), converted to solid angle by `distance² / abs(cos θ)`; pbrt has no solid-angle sampler for it. |
| Karis, "Real Shading in Unreal Engine 4", SIGGRAPH 2013 course notes | **Not read** (PDF; it was not read for R87 either) | — | Its tube light's representative point and normalisation are known here only through the next row. |
| Tardif, "Area Lights" (the author's site) | **Secondary** (an account of Karis 2013 and Frostbite) | — | A tube's specular takes the point of the segment nearest the reflection ray, pushed out by the tube's radius, and the sphere light's widened roughness `saturate(R/(2·dist) + α)` with the tube's radius put in its place; the diffuse from the two ends' cosines over a combined distance; no comparison with a reference, no failure stated. |
| Howell's catalogue of configuration factors, B-71 (a surface swept by an infinite line, seen from an element) | **Not read** (the formula is an image the tool cannot read) | — | — |
| Platform illuminance (BS EN 12464-1:2021 through a designer's page; a rail engineering article) and T5 lamp data sheets (28 W, 1,149 mm, 2,600 lm at 25 °C) | **Secondary** (a search engine's account of each) | — | 100 lux maintained for a subway between platforms, 150 lux asked for accessibility; a 28 W T5 2,600 lm over 1.149 m, about **2,260 lm a metre** bare. Used only to check the design's arithmetic below, never as a constant. |

**What was derived here**, in place of what could not be read, is arithmetic that can be checked
by hand, and it was checked by quadrature (a scratch script on the CPU, double precision; its
figures are in the sections below): the closed form's agreement with the integral it stands for,
the tube's photometry, and the tube against its line.

## What a line light is

**A tube is a Lambertian cylinder**: a diffusing lamp or a strip under an opal cover has the same
luminance seen from every direction. An element `dl` of it, seen at an angle θ from its axis,
shows the projected area `2R·sin θ·dl`, so the line it shrinks to has an intensity a metre that
falls with `sin θ`: **I(θ) = I⊥ sin θ**, end-on nothing. That is the model `ltc_line.fs` integrates
(its `sin θ` is the `d/r` in the integrand below), and the one taken here, not a line of isotropic
points: a tube seen end-on is a disk, not a bright line.

**Its photometry, derived.** The flux a metre of a line of `I⊥ sin θ` is `∫ I⊥ sin θ dΩ = I⊥ ∫₀^π
sin θ · 2π sin θ dθ = π² I⊥`. So a tube named by its **luminous flux a metre** Φℓ (lm/m) has
**I⊥ = Φℓ / π²** candela a metre, and its luminance is `Φℓ / (2π² R)` (its exitance is its flux a
metre over its circumference, and a Lambertian exitance is π times the luminance) — which is the
number a fixture's emissive mesh takes to match its light, as a globe takes `I / (πr²)` today. A
T5 tube of 2,260 lm/m and 8 mm radius is about 14,300 cd/m².

**The diffuse integral.** With the shading point at the origin, its normal `+z`, the segment from
`p1` to `p2`, `wt` its direction, `po` the foot of the perpendicular and `d = |po|`, a point of the
line is `po + l·wt` at distance `r = √(d² + l²)`, its cosine at the receiver `(po.z + l·wt.z)/r` and
its `sin θ` to the axis `d/r`. The irradiance is

`E = I⊥ · w · G`, `G = ∫ d (po.z + l wt.z) / r⁴ dl = ½[(Fpo(d,l2) − Fpo(d,l1))·po.z + (Fwt(d,l2) − Fwt(d,l1))·wt.z]`

over the segment clipped at the receiver's horizon, `w` the reach's window (below). `G` is
`ltc_line.fs`'s `I_diffuse_line` times π/2, and `ltc_line.fs`'s `R · I_diffuse_line` is the same
integral for a cylinder of radius `R` and unit radiance, divided by π. **Checked**: against a
50,000-step quadrature of the integrand, `G` agreed to 1.5e-11 and 4.5e-11 (two segments above the
horizon), 5.5e-9 (one crossing it, clipped) and 3.3e-7 (a 30 m segment rising from 0.3 m beside the
point, where the quadrature is the coarser of the two). A long line facing the point gives
`G = π/(2d)`, so **E = Φℓ / (2π d)** — the cylinder's own law; the quadrature over a 2 km line put
`E · 2πd` at 1.000000 at 0.5, 3 and 10 m.

**The tube against its line.** The line form is exact for a facing receiver at any distance the
tube allows: a Lambertian cylinder, integrated over its visible surface (a 4 m tube of 5 cm radius,
180 angles × 800 steps), and the line of the same flux agree to **0.9986 to 0.9999** facing it from
10, 3, 2 and 1.5 radii (the axis parallel to the receiver's plane and straight over it), and from
10 radii with the axis seen 30° above the plane. **Where the two part is the horizon**. In these
cases the axis lies parallel to the receiver's plane and the point sees it at an elevation above
that plane (its nearest point at 90° less the angle from the normal): seen at **15° from 3 radii**
the line gives **0.983** of the tube's light, and at **5° from 6 radii 0.900** (`check.ps1`: the
segment's centre at `d·(0, sin t, cos t)`, the axis along x, the normal +z, `t` the angle from the
normal, 75° and 85°). The tube seen from there spans asin(R/d) either side of its axis (19.5° from
3 radii, 9.6° from 6), so its lower edge lies below the receiver's horizon, where the clamped
cosine gives nothing rather than less, and the line's one cosine at the axis falls short of the
tube's mean. That is a few percent of a light that is itself at a
grazing cosine, so the line form stands, and the error is the tube's angular radius asin(R/d)
against its elevation above the receiver's plane (a case can hold each figure with its own
geometry, below). **At `d → 0` the line form has no limit**
(`G ~ 1/d`): a receiver cannot be inside the tube, so `d` is floored at the tube's radius, and at
1e-4 m for a tube of no radius as a point light's falloff floors its distance (`brdf.slang`). A
segment that passes through the shading point is that case; the scratch script's first try at one
returned 3.6e14 before the floor.

## The forms for the specular lobe

**Linearly transformed cosines (the line form).** The GGX lobe at a view is approximated by a
clamped cosine under a 3 × 3 transform `M`; integrating it over any shape is integrating the
plain cosine over the shape transformed by `M⁻¹`, which for a line is the closed form above run
on the two transformed ends `M⁻¹p1`, `M⁻¹p2`, times the width factor `1/‖Mᵀ n‖` (`n` the unit
normal of the plane through the point and the segment as it is, before the transform), times the
lobe's norm and Fresnel from the second table. **What it costs**: one pair of table fetches a pixel (at the surface's roughness and
`√(1 − n·v)`; shared by every line light at the pixel), two matrix-vector products a light, the
closed form, a cross product, a normalise and the width factor. **What it gets right**: the
highlight is the lobe integrated over the actual segment, so a glossy floor shows a long tube as a
long streak whose length and fade follow the tube and the roughness, and the specular light is a
function of the segment's ends, so the cut and the fill of [the cap](lights-by-reach.md#the-cap)
can split it (below). **Where it fails** (from the fitting code and the form; the paper's own
accuracy figures were not read): the fit is three numbers a cell and isotropic GGX, so a lobe's
shape is approximate wherever GGX is not a skewed cosine, worst toward grazing views (the table's
last column is θ = 1.57 rad, and the fit's samples thin out there) and at the smallest roughness
(α floored at 1e-5, where a 64-cell axis is coarse); the width factor treats the strip as thin
**after** the transform, so a tube seen close and at grazing, whose transformed width is not thin,
is off by an amount nobody has measured here; the end caps are dropped (a tube's ends are a few
square centimetres). Its error is a function of roughness and view angle alone and is measured,
not assumed: the reference below integrates the engine's own BSDF over the segment by quadrature
and tables the form against it.

**The representative point** (Karis 2013, known here through a secondary account only). The point
of the segment nearest the reflection ray is taken as the light's one direction, the BSDF
evaluated there, and the lobe widened (roughness raised by the tube's radius over twice its
distance) to stand for the tube's width, with a normalisation for the energy. It needs no table and
costs a point light's shading and a closest-point solve. **Where it fails**, by construction: a
single direction cannot give a long tube's highlight its length on a smooth surface (the lobe is
widened in every direction, not along the tube), the normalisation is the sphere's in the account
read and its error for a long segment is not stated anywhere read; a point a part can be taken
for the shadow's parts, but their sum is not the whole light's. **Not recommended** (the choice is
the owner's, [below](#choices-left-to-the-owner)): its constants are not read in a primary source,
and it has no second implementation to be held to.

**Not considered further**: a stochastic pick of points along the tube (it needs frames or
neighbours to settle, which [the cap](lights-by-reach.md#the-cap)'s rule rules out for the
resolve: a frame is right by itself), and Peters' projected-solid-angle sampling for the resolve
(the same reason; it is the path tracer's later choice, R346 below).

## Shadowing a segment by rays

A point light's shadow is one ray. A segment's visibility from a point is a function along it, and
its exact answer is the unoccluded parts' integral. **The form chosen** splits the clipped segment
into `K` parts of **equal angle as seen from the point** (the closed form's own parameter: `φ =
atan(l/d)`, from `φ1` to `φ2`), traces **one ray to each part's middle angle**, and adds each part's
own closed form, diffuse and specular, weighted by its ray's answer:

`L = Σₖ vₖ (diffuseₖ + specularₖ)`, `vₖ ∈ {0, 1}`.

Both integrals are **additive over parts of one segment** (the LTC's width factor depends only on
the plane through the point and the line, the same for every part), so with every ray seen the sum
is the unshadowed light to rounding, and with every ray blocked it is zero: exact at both ends,
and between them a `K`-step quadrature of the visibility along the angle, which is where the
integrand's weight lies (a part `dφ` carries `cos²φ` of a facing line's light, so equal angles
put the rays where the light is). **`K` is a function of the point and the segment alone**: the
subtended angle `Δφ = φ2 − φ1` over a step of π/4, rounded up, from 1 to `k_max` = 4 — a strip
overhead (Δφ near π) takes four rays, a fixture 30 m away (a few degrees) one. Every ray stops
short of the line by the bias and the tube's radius (`spot.z`, as a globe's does today), so a
tube's own sleeve never shadows it. **What it gets wrong**: a penumbra is `K + 1` levels, not a
ramp, so a pillar between a platform and its strip casts a stepped edge where the light changes
part; at `K` = 4 the step is a quarter of the strip's light where the angles are even. It is
deterministic (the same point traces the same rays in every frame), which is what the resolve's
rule asks.

**Under the cap on shadow rays** (R213: at most `renderer.shadow.light_rays`, 8, a pixel). The
ranking is unchanged: a line light is a candidate weighted by its unshadowed irradiance at the
point, `I⊥ w G` (which no eye moves), beside the point lights' luminance times `n·l`. **The cut
counts rays, not lights**: the ranked candidates are taken in order while their rays (`K` for a
line, one for a point) fit in the cap; the first that does not fit and every one under it are
added at the fill. So the cap still bounds a pixel's rays at 8 (two strips overhead at `K` = 4
take all eight) and Lightcuts' bound holds as it is written, because the weight is irradiance for
both kinds. **Under the cascaded maps** a line is unshadowed, as every lamp is, and the faint test
(R115) takes a line whose whole unshadowed light is under the tolerance at the pixel's sun
visibility, as it takes a point.

## How the light grid finds a segment's cells

A point light's grid entry is a sphere of its reach; a segment's is a **capsule**: every point
within the reach of the segment (the window below is zero outside it, exactly). The builder solves
a row of cells at a time today (`gfx::build_light_grid`: the x-interval a sphere meets in a row);
a capsule meets a row in one interval too, since it is convex: the union of the two end spheres'
intervals and the finite cylinder's (a quadratic in x, clipped to the segment's slab), grown by the
margin the spheres take (`gfx::light_grid_margin`). `light_grid_culls_at` and
`light_grid_reaches_all` take the eye's distance to the segment where they take its distance to a
centre. **The window** is Karis's on the nearest distance to the segment, `(1 − (dmin/r)⁴)²`
multiplied into `I⊥ G`, not applied element by element inside the integral (which has no closed
form). Checked by quadrature for one geometry, a 10 m line seen broadside and facing, with a
reach of 15 m: the nearest-distance window gives 1.0002 of the per-element one at 1 m (a fifteenth
of the reach), 1.004 at 3 m (a fifth), 1.043 at 8 m (eight fifteenths), **1.167 at 12 m (four
fifths)**. The ratio grows as the line lengthens against the reach, since more of it lies far
from its nearest point: the same line with a reach of 6 m gives **1.163 at 3 m**, half the reach.
Both windows are zero beyond the capsule, so the cull stays exact and only the falloff's shape
near the reach differs, which is a limit put on a light so it can be culled, not a physical law.

**The default reach**: the fire's rule on the tube's broadside intensity, `√(I⊥ L / 0.05 lux)` from
the segment, at most 400 m (`k_fire_max_reach_m`). A 150 m platform strip of 2,000 lm/m reaches
the cap; as for a street head ([more lamps than the room](lights-by-reach.md#more-lamps-than-the-room)),
**an author names `reach_m`**: a station's strip lights its platform and walls within 10 to 15 m.

## The design, staged

### What the lamp gains

`engine.scene.Lamp` version 3, additive: **`length_m`** (0, the default: the point or spot it
was, to the byte), **`axis`** (the tube's direction, any length, read to unit length in f64;
required with a length; in the world on a scene's `lamps`, in the prop's frame on a prop's,
turned and stretched with each placed instance as `direction` is, the length scaled by the axis's
stretch), and **`flux_lm_per_m`** (lumens a metre with a sky; the stand-in's units without), which
a tube reads in place of `intensity`. `position` is the tube's centre and `radius_m` the tube's
radius (the shadow rays' stop and the line's distance floor). A tube with a cone is refused naming
the lamp and the field (a strip that lights one way is a ribbon, which is the area light R246 owns),
as is a length without an axis or a flux. A prop's scale multiplies the flux a metre by the scale,
so the tube's whole flux goes by the square, as a point lamp's intensity does.

**`gfx::ResolveLight` does not grow** (64 bytes): a new type `k_light_line`, with
`position_radius` the centre and the reach, `color_intensity` the colour and `I⊥` in the frame's
units, `direction_type.xyz` the half-segment (centre to one end, its length half the tube's) and
`w` the type, `spot.z` the tube's radius. **Six tests read a light's type by a threshold**: five
take `w >= 1.5` for a directional light (`light_sample` in `material.slang`, the resolve's
leading-light count and its sky test, `path_trace.slang`, and `light_grid.cpp`'s `directional`),
and `light_sample` takes `w >= 0.5` for a spot (`material.slang`, the line after the directional
test). A type above 2 would read as directional in the first five, and were it not, as a spot in
the sixth; `light_sample` is called by the resolve's ranking walk and its one walk and by the path
tracer, so a branch before one call site does not keep a line from it. The stage that adds the type
makes all six equalities, in the same commit, and cases hold a line light out of the leading
lights and out of the spot's cone.

### Stage 1 (R333's build): the light, its shadow, its cells and its reference

- **The shading.** In the resolve's one walk, a line light takes a branch of its own before
  `light_sample`: the clip, the parts' angles, `K` closed forms for the diffuse and `K` LTC line
  integrals for the specular (the table fetched once a pixel), the parts' rays, the sum. **The
  diffuse lobe's Fresnel** (`brdf_eval` takes `1 − F(v·h)` per direction) is taken at the half
  vector of the direction to the clipped segment's nearest point: one Schlick term for the whole
  light, an approximation the reference measures. **Foliage** takes the line's diffuse closed form
  for the sheet and its transmitted and sphere terms at that same direction. The branch is behind
  a specialization constant that the load sets only where the scene's file or a prop names a tube,
  as `k_spec_scene_light_cap` is set (the stage takes its bit then): **a scene with no tube compiles
  the resolve it compiles today**, its pipeline statistics word for word.
- **The table** (for the recommended specular form; the owner chooses, [below](#choices-left-to-the-owner)).
  64 × 64, the fitting code's parameterisation, **fitted in the tree to the
  engine's own BSDF** — `brdf_reference.h`'s GGX, Smith height-correlated visibility, Schlick
  Fresnel — by a host tool written from the published method (a port of `fitLTC.cpp` is allowed by
  its BSD two-clause licence, whose **condition** is that the ported file itself keeps the
  copyright notice and the licence's text, beside the line in `third_party/LICENSES.md`; the
  licence's citation of the 2016 paper is a **request**, which the page and the tool honour), not
  taken from the published tables, whose masking term was not read and need not be the engine's.
  Two RGBA16F layers, **64 KiB**, made at the load only when the scene has a tube; committed as the
  tool's output beside the tool, with a CPU case that fits a handful of cells again and finds the
  committed numbers.
- **Its cells**: the capsule in `build_light_grid`, `light_grid_culls_at` and
  `light_grid_reaches_all`; `light_grid_tests.cpp` gains the capsule under the same rule as the
  sphere — every point where a line's window is above zero, by the reader's f32 arithmetic, has
  its bit; points ulps either side of every cell face the capsule crosses.
- **The reference in double**, beside `brdf_reference.h`'s point light: the clipped closed form,
  the parts, and the LTC line with the same committed table (the shader's form, mirrored), and a
  second function that integrates `eval` over the segment by quadrature (the form's truth). CPU
  cases: the closed form against the quadrature (to 1e-6 relative, where it measured 1e-11 to
  3e-7), the parts summing to the whole, the tube against its line at the horizon (each figure with
  its own geometry: 0.983 seen at 15° from 3 radii, 0.900 at 5° from 6 radii, the axis parallel
  to the receiver's plane, as bounds the angular radius against the elevation states), and the
  LTC's specular
  against the quadrature tabled by roughness and view angle, its bound pinned at what it measures.
- **The resolve held to the reference**, `lamp_tests.cpp`'s floor rig with the globe's lamp made a
  tube (4 m, 2 cm, 2.6 m up): the light (with it less without) held at every third pixel to the
  reference's form within the point lamp's 2% and 0.002, on a rough grey floor and a glossy one;
  under traced shadows a slab under part of the tube, the floor's pixels that see every part and
  none held to the unshadowed and to zero, and the pixels between held to the reference's own
  parts and rays; the grid on and off the same bytes; the cap at 8 and at 3 with two tubes and a
  point, the same bytes with the grid and without and the rays counted; a scene with no tube the
  bytes and the pipeline statistics of main's.

### Stage 2 (R346): the path tracer lights the frame's lamps

The reference path tracer read `frame_lighting`'s array, which holds the stand-in's two lights or
the moon and **no lamp and no fire** (renderer.md, "Lamps"): no lamp had a reference picture.
**Points and spots, and the fires' lights with them, were written on 2026-12-10 (R346); the tube
waits for R333**, and is sketched at the end of this section.

**What was read for many lamps.** The two editions of pbrt, through the fetch tool (each page whole,
its account read; the book's text is © Pharr, Jakob and Humphreys under **CC BY-NC-ND 4.0**, read
on both pages' footers before anything was taken). Nothing of its text or code is taken: the rows
below say what each section says in this page's own words, the two estimators' forms are
mathematics, and one number is the book's, cited as such.

| Source | Read how | What it says that matters here |
|---|---|---|
| pbrt, third edition, §14.3 "Direct Lighting" | Through the fetch tool, whole | Two strategies, **both unbiased**: an estimate of every light's term, summed (splitting), or one light picked and its term divided by its probability; the probabilities may be any that are nonzero wherever a light contributes, and the closer they follow each light's contribution the more efficient the estimate. The section favours every light when a pixel takes few samples, for the lower noise, and allows one light where many samples a pixel share that work. No measured comparison. |
| pbrt, fourth edition, §12.6 "Light Sampling" | Through the fetch tool, whole | The one-light estimator `f_j / p(j)` (its equation 12.2), unbiased where `p(j) > 0` wherever `f_j ≠ 0`; samplers uniform, by power, and by a light hierarchy (a BVH weighted by an importance of the light's power, bounds, cone, distance and the surface's normal), the last pbrt's default; every light at a point is said not to be workable at thousands of lights, with one scene of 8,878 lights as the case (the book's number, cited). |
| pbrt, fourth edition, "Light Sources: Further Reading" | Through the fetch tool, whole | The many-light literature by title: Ward 1991 and **Shirley, Wang and Zimmerman 1996** ("Monte Carlo techniques for direct lighting calculations") as the early work, Conty Estevez and Kulla 2018 as the light BVH pbrt's sampler follows, Bitterli et al. 2020 (ReSTIR). **None of these papers was read**: what they say is known here only through that page's one-line accounts (secondary). |

**The choice, and why.** **Every light a vertex, one shadow ray each, is the default**: pbrt-v3's
first strategy with one sample a light — a fire's light and a lamp are delta lights, so one ray is
a term's visibility exactly and splitting it further buys nothing. A reference is a picture another
is judged against pixel by pixel, at hundreds to a thousand samples, and the frame carries at most
`k_max_fires` (64) fires and `k_max_lamps` (256) lamps, each windowed to zero past its reach, so the
sum adds only the lights that reach a vertex and **has no selection noise**: a pixel-centred direct
picture is the converged one at a single sample, which is what lets the cases below hold it to the
model with no statistics at all. **The other is built beside it** (`ReferenceSettings::one_lamp`,
`gfx::k_pt_one_lamp`, a comparison's knob reached only from that struct: no host sets it): one
light a vertex chosen with probability `p_j = w_j / W`, `w_j` the luminance of light j's unshadowed
term at the vertex and `W` their sum — pbrt-v4's equation 12.2 with probabilities that follow each
light's own contribution there, which pbrt-v3 calls the efficient choice and which a vertex can
afford exactly for the few hundred lights of a frame, where pbrt-v4's power and hierarchy samplers
exist for scenes of thousands that cannot — its term weighted by `W / w_j` and its one ray traced.
**Its mean is the same sum**: `E[X] = Σ_j (w_j / W) · v_j L_j W / w_j = Σ_j v_j L_j`, every light
of nonzero term having `w_j > 0`; its variance a channel is `Σ_j v_j L_j² W / w_j − (Σ_j v_j L_j)²`,
which the resolve-and-one-lamp case below computes from the model and holds the mean of 256 samples
to five of its deviations.

**The choice is a one-pass weighted reservoir of one** (a light kept at its turn with probability
`w_j / T_j`, `T_j = w_1 + … + w_j` the running sum). Its source is not read here — it is the form
the ReSTIR line of work builds on (Bitterli et al. 2020, named above, not read) — so it is derived
on this page: candidate j is kept at its turn with probability `w_j / T_j` and survives each later
turn k with probability `1 − w_k / T_k = T_{k−1} / T_k`, so `P(j) = (w_j / T_j) Π_{k>j} T_{k−1} / T_k
= w_j / T_n = w_j / W`. **It draws one uniform a vertex and keeps the path's stream**: the uniform
comes from a side state of the path's (its state with a constant mixed in, never advanced) and is
rescaled at each candidate to a fresh one — kept, `u ← u T / w`; passed, `u ← (u T − w) / (T − w)`,
each uniform on [0, 1) given the outcome — so the draws after the vertex (the BSDF's direction, the
roulette) are the every-light form's, and the two forms' pictures differ by the choice alone. The
rescaling spends the float's resolution, a factor `T / w` at a kept candidate.

**What a vertex costs.** Both read every light's record and call `light_sample` for it (a distance,
the window, the cone) and the BSDF for each light whose term is not zero; the default then traces a
ray for each of those, the other rescales one uniform for each and traces one ray. A light past its
reach, outside its cone or behind the surface adds nothing and spends no ray under either. The path
tracer walks the frame's array, not the light grid: the grid's cells are another row's (R353) and a
reference pays a record a light, not a ray. The cost measured is below.

**How a fire and a lamp reach it.** The path tracer reads the frame's fires and then its lamps where
the frame uploaded them for the resolve, from the first fire — **R347's convention**, the range a
traced hit is lit by (`light_count − fire_lights − lamp_lights`;
[renderer](../subsystems/renderer.md#what-a-traced-hit-is-lit-by)), written from the same quantities
(`SceneRenderer::frame_lamps_address`, `PathTraceParams::lamps` and `lamp_count` = `fire_lights +
lamp_lights`, a row of the block, 368 to 384 bytes): the same records in the same units, so the
reach, the cone, the colour and a globe's radius (its ray stops that far short of the centre) are
the resolve's to the bit, and `light_sample` and `brdf_direct` are the resolve's functions. The
reference records its one frame at its own clock (`ReferenceSettings::world_time_s`), so a fire's
flickered light is the one that frame burnt. The array's leading lights stay what the path tracer
read before, so each light is lit once. **Neither the resolve's cap on a pixel's rays nor its faint
light's borrowed answer is taken**: a reference traces what it adds. A scene with no fire and no
lamp reads nothing of this and draws no random number for it.

**A lamp's emissive globe is lit by bounce twice.** A bounce ray that lands on a lamp's emissive
glass carries its emission (weight 1, as every emitter), and the lamp is also sampled directly as
its point light, so from the second vertex on such a lamp lights twice: from far enough off, a globe
of `L = I / (π r²)` (renderer.md, "Lamps") adds `I cos θ / d²` again, the point light's own term. A
lamp with no emissive globe is free of it, and so is the direct light (`max_bounces` 0) the cases
below hold. **R366 proposes counting the two once.** What was read of the resolve's own bounce: a
traced hit brings back its surface's emission (`hit_shade.slang`'s header), and gi_update's bounce
is the code it was copied from, so the resolve's indirect light may count a globe the same way; that
was not read further.

**What holds it** (`reference_lamps_tests.cpp`, the direct light alone — no bounce — at the pixels'
centres, a light's light the frame with it less the frame without, against `brdf_reference.h`'s
`direct` in double through `hit_lamps_reference.h`, within the lamp cases' 2% and 0.002): one point
lamp over a grey floor (roughness 0.5); one fire over the floor, its light as the frame burns it at
the reference's clock, which is **the one case that holds the fire being read** (an address past
the fire reads the slot behind the frame's one light, a zero record that lights nothing, and the
floor falls short of the fire's term); a spot inside its inner cone and through its falloff, and
past its outer cone the bytes of no spot; two lamps and a slab hiding the first from part of the
floor, both pictures carrying the stand-in's two leading lights and a fire, which holds an address
that skips the leading lights, and, with the address at the fire, a count that leaves the fire out
(the difference becomes the fire and the first lamp) — not the fire itself, since an address past
it reads the two lamps and then slots `record_frame` never writes, zero on a fresh device — the
shadowed pixels the model with that lamp removed, outside a band at each shadow's edge (the floor points
whose segment to a lamp meets the slab grown by 5 cm and not the slab shrunk by 5 cm); the resolve
against the path tracer on three lamps (two points and a spot of three colours) and the slab, the
same allowance and a half's rounding of each of the resolve's pictures, with every lamp traced at
every pixel (`renderer.shadow.light_tolerance` 0, three lamps under the cap); the one-lamp
estimator's mean over 256 samples against the every-lamp value; and with no fire and no lamp both
estimators giving one picture, and a fire and a lamp the frame does not light (`scene_lights` off)
giving the picture of none. **Not held by a case**: a light past the first vertex (the same function
at every vertex, times the throughput), a globe's radius, foliage, and a sky — the units under a
sky are shared by construction (the same records, burnt at `1 / k_sky_sun_lux`, and `sky_light_at`
applied to directional lights alone, which no fire or lamp is).
Measured on 2026-12-11, msvc-debug on the RTX 5090 (worst error as a share of each case's
allowance): the point lamp 2,485 floor pixels, worst 3.5e-5; the fire 2,441, worst 7.8e-5; the
spot 84 pixels inside its inner cone, 220 in its falloff and 2,132 past its outer cone, worst
6.0e-5; the slab 1,875 pixels seeing both lamps and 131 the second alone, worst 5.1e-5; the resolve
against the path tracer on 2,133 pixels (308 with a lamp hidden), worst 0.099, and the one-lamp
mean at worst 3.1 units of its bound (five allowed) on the 2,131 pixels where it chooses among two or three.
With one lamp the one-lamp form is not the every-lamp form's bytes: its weight `W / w` is 1 only
to the GPU's division (2.5 ulp in Vulkan's precision rules), so that case holds the two
pictures to 4 ulp: 1.0 ulp at worst, measured. On the titanxp profile (no cluster structures) every case skips with the reason.

**The cost** is not measured yet. What will be: the reference's GPU time per sample (`trace_ms`
over the samples in engine-view's `--reference` summary, 64 samples of 640 × 360) at 0, 1, 8 and
256 lamps, against the build before this stage at 0 and 256, each flight with its `machine_state`,
flown on a quiet machine after 2026-12-11's merge rather than beside the night's other work on the
card. Until then nothing here says what a lamp costs a sample; the cases above are what hold the
stage. **2026-12-15:** the two mornings' figures for `trace_ms` (R346's row: 0.0045 to 0.0061 ms
a sample at 640 × 360, every scene, both builds, flat from no lamp to 256) are kept there as taken,
and they are not the integrator's time: each is the reply's top-level `trace_ms` over its
`samples` (2026-12-14: 64 samples in batches of 8; 2026-12-15: 576 in batches of 32), flat in the
batch's size as in the lamps, while the wall slope between 64 and 576 samples of one load moved from
0.02 to 0.23 ms a sample with the lamps. The code as read times each batch's dispatch, so no reading
of it gives that figure. R407's measurement (2026-12-16, RTX 5090, driver 621.24, beside other
rows' device tests) found why: at 640 × 360, 576 samples in batches of 32, 256 lamps against none
moved the host's wait by 120 ms and the batch's zone and its submission's span by nothing, the
wait a batch grew with the batch's samples, and at 128 × 96 the wait a sample was the same while
the zone fell ninety-fold; the plain end mark did not wait for the dispatch's threads, and the
zone is drained since ([renderer](../subsystems/renderer.md#reference-renderer), "Cost."). From
that flight's host wait, a lamp's cost is about 0.21 ms a sample at 256 lamps (0.23 against 0.025
a sample, either size, an upper bound beside the other work); the morning figures are not
re-flown, so this paragraph's per-lamp cost stays owed to a quiet flight.

**The picture** is not measured yet either. What will be, in the same flights: the no-lamp scene
(`lamps-0`) and the glass street, this stage against the build before it, where the same bytes are
expected because neither has a fire or a lamp; and the campfire, where a difference is expected —
the fire's light added — and is reported as a count of the pixels that moved and the largest
difference, not judged by it. Until then the claim that a scene with no fire and no lamp draws what
it drew rests on the last case above (both estimators one picture with none, and a fire and a lamp
the frame does not light giving the picture of none).

**What is left for a tube (R333).** Its sample by one point on its clipped segment uniformly in the
angle φ (a density of `1/Δφ` a radian, which `dl = d sec²φ dφ` turns into a density a metre; pbrt's
uniform sampling of the cylinder's surface by area is the other choice), its ray to that point; with
samples accumulated the picture converges to the tube with its true penumbra, which is what the
resolve's `K`-step shadow is judged against. It joins `lamps_direct` as a lamp does, after the fires
and the lamps. Peters'
projected-solid-angle sampling is the variance reduction to take later, once its paper and its
code's licence are read.

### Stage 3 (R347): the bounce's and the reflection's hits lit by the lamps

At the traced reflection's hit and the bounce's hit (`hit_shade.slang`) **the sun was the only
direct light**: the hit adds its surface's emission and the sky's ambient (the hemisphere of sky
and lit ground), and no point light, lamp or tube reached it. **A station underground has no sun
and sees no sky**, so its bounce was dark and its floors reflected unlit walls, whatever lamps it
held. Both hits have a point and can ask the light grid as the resolve does ([lights by
reach](lights-by-reach.md#what-was-taken) lists what each reader would ask).

**What was built** (R347, 2026-12-10; [renderer](../subsystems/renderer.md#what-a-traced-hit-is-lit-by)
has the rules): `renderer.lights.hits`, off by default, `unshadowed` or `shadowed`. Each hit walks
the grid at its own point and adds every fire and lamp past the array's leading lights through the
resolve's own `light_sample` and BSDF; `shadowed` traces one ray a hit toward one lamp chosen with
probability proportional to its unshadowed luminance there and weights the answer so the mean over
frames is the shadowed sum (a one-sample estimator with the unshadowed sum as its control variate:
exact wherever every lamp is seen or one lamp reaches the hit). The choice is seeded by the pixel,
six bits of the frame's index and the params' own clocks (the world clock as the water reads it,
the cache's step), so its period is long wherever the world's clock runs or the bounce steps, and
64 frames where both are held. The array's leading lights (the stand-in's two orbiting point
lights, a sky's moon) are skipped because no hit was ever lit by them and the row adds the scene's
fires and lamps alone: a stand-in scene's hits still lack the two, and a sky's night hits the
moon's direct light. The measurement sweep's light-shadow term leaves the hit's ray out as it
leaves the resolve's. Off is bit 24 of the resolve's
specialization word unset: the pipelines the tree made before. **A tube joins at the walk**: its
`light_sample` (stage 1's clip and closest point) is all a hit would need; its K-part shadow would
stay the resolve's, and a hit would take one ray toward the tube's chosen part as it takes one
toward a chosen lamp.

**The reference** (`domain/gfx/tests/hit_lamps_reference.h`, double, beside `brdf_reference.h`):
a lamp's light at a point as `light_sample` gives it, a lit surface's radiance by
`brdf_reference.h`'s `direct`, and the first bounce's irradiance at a receiver in a closed convex
room, the lamp-lit faces integrated by the midpoint rule (64 × 64 cells a face) with the BSDF's
radiance towards the receiver, not a Lambertian's. **What it is held against**
(`hit_lamps_tests.cpp`): a mirror floor's reflection of a lamp-lit wall, with a board whose shadow the shadowed value keeps; a spot's cone at the hit; the bounce's first bounce in a closed box seeing one wall; the bytes of a scene with no lamp and of the cascaded maps at every value; the pipelines' statistics with the value off. Measured on the RTX 5090 (2026-12-10): the mirror's floor pixels (4,552, 731 of them seeing the board's shadow) at worst 4.3% of their allowance (lamp_tests' 2% and 0.002 and a half's rounding of each picture), the spot's (212 inside the inner cone, 784 in the falloff, 4,173 past the outer) at worst 4.1%, and the box's nine wall points 0.09% to 0.68% from the integral, held at 2%. With the hits' word forced to zero the mirror case fails (the on-against-off check). **The second leg** (2026-12-10) added what the one-lamp cases could not hold: with one lamp `total / chosen_w` is 1 and a hidden lamp gives zero, so the shadowed value's choice was held by nothing. Two lamps of one colour (3 and 1.5) in the mirror room, the board hiding one or the other from parts of the walls: of the floor pixels held, 3,271 see both at their wall point, 968 one, 91 neither; over 256 shadowed frames every no-variance pixel is its value at worst 0.048 of its allowance, every one-hidden frame is one of the estimator's two outcomes (394,707 pixel-channel-frames at S, 348,717 at the low one, none at neither), and the mean is within the model's allowance at S plus five standard deviations of a mean of N choices (the reference's own variance, `shadowed_estimate`): worst 0.50 of that bound and 3.20 deviations at 256 frames, 0.51 and 3.21 at 64, over 2,904 pixel-channels. The seed's clocks: the mean over 256 frames moves from the 64's in 2,808 of 2,904 and its rms from the shadowed sum falls 0.0040 to 0.0021 (the half a fourfold N gives). **Broken on purpose**: the weight dropped and the clocks taken out of the seed, the two-lamp case fails (no-variance pixels 40× their allowance, no frame at the low outcome and 348,012 at neither, the mean 1.7 of its bound, 11 deviations; 0 of 2,904 moved, rms 0.0151 both) while the one-lamp mirror case still passes, which is why it could not hold the choice; the C++ word's first light at 0 and its shadowed bit off fails the stand-in case (66× its allowance: the stand-in's two lights read at the hits) and the two-lamp case (no frame at the low outcome). **Off against the base's binary**, not the row's own module: the resolve's and the bounce's sample pipelines keep every driver statistic and the captures their bytes on `lamp-room` and `glass-street` ([renderer](../subsystems/renderer.md#what-a-traced-hit-is-lit-by) has the run and what every build pays). The profile with no ray queries skips the traced cases and holds the bytes; the statistics case finds the lamps-on pipelines larger (the resolve's fragment binary 494,336 to 514,560 bytes, the bounce's sample 490,624 to 554,240) and the off ones the base's.

**What it costs** (RTX 5090, 3840 × 2160, `--raster rt --shadows rt`, the bounce with its guide and memory, at midnight for the fixtures and 15:00 for the forest; median GPU ms; the reflection is inside the resolve, the bounce's hits in its sample pass, `gi_trace` on the fixtures and the zone `gi sample` on the forest). **Rounds 1 and 2** (the first leg, 00:49 to 01:25; slot-1's msvc-release at 143f44515) **were flown beside other rows**: a test process at every mark, a second `engine-view` beside round 2's grove. **Rounds 3 and 4** (the third leg, 05:24 to 05:36, the tip 0c5335154, the same arguments, the values in reverse in round 4, a warm flight a scene first and never a side) **and the forest's stand** (04:49 to 05:48) were flown with nothing else of the night's running: at every mark no compiler, linker, test or other engine process, 27.0 to 27.6 GB free physical, 25.8 to 25.9 GB free on the card, the card idle (4 to 5%, 66 to 69 W) before each flight, others' CPU 6 to 20% (the owner's desktop); every flight asked `--wait-quiet 20` and none `--require-quiet`, so their figures are upper bounds on a machine the chain's marks call unmarked. The fixtures: 240 frames after 300, the accumulation off, one process a flight. The board's power is `nvidia-smi`'s median over the looks with the card at 90% or more (another instrument than the owner's meter).

| scene | value | span, rounds 1, 2 (beside others) | span, rounds 3, 4 (quiet) | resolve (quiet) | bounce's sample (quiet) | W (quiet) |
|---|---|---|---|---|---|---|
| lamp-room (2 lamps) | off | 3.96, 3.94 | 3.95, 3.96 | 1.97, 1.97 | 0.65, 0.65 | 398, 398 |
| | unshadowed | 4.17, 4.13 | 4.13, 4.14 | 2.06, 2.06 | 0.70, 0.70 | 404, 405 |
| | shadowed | 4.10, 4.16 | 4.13, 4.16 | 2.06, 2.07 | 0.71, 0.71 | 408, 407 |
| grove-lamps (6 lamps, scratch scene) | off | 9.31, 9.92 | 9.86, 9.92 | 6.76, 6.78 | 1.00, 1.03 | 348, 346 |
| | unshadowed | 10.22, 10.17 | 9.62, 10.17 | 6.62, 6.75 | 1.12, 1.39 | 362, 350 |
| | shadowed | 10.57, 10.51 | 10.44, 10.48 | 7.12, 7.09 | 1.23, 1.23 | 354, 354 |

Against `off` in the quiet rounds, beside the spread between one value's processes: **`lamp-room` +0.18 ms (4.6%) unshadowed and +0.19 ms (4.9%) shadowed**, of which the resolve +0.10 and the bounce's sample +0.05 to +0.06, over a spread of 0.01 to 0.03 ms between processes: told apart, and the four rounds agree. **The grove +0.57 ms (5.8%) shadowed** (the resolve +0.34, the bounce's sample +0.22) over a spread of 0.04 to 0.06; **unshadowed is not told apart** (+0.00 at the mean, its two processes 9.62 and 10.17, one with its resolve below off's), and the first rounds read it +0.3 to +0.9. The board draws 6 to 10 W more with the room's hits lit and 2 to 16 W more in the grove.

**The forest's stand** (the staging, the standing pose of 150 s, the owner's settings with the accumulation on and micromaps, `renderer.frame.zones=true`, 720 frames a flight after 300 (three repeats of 240), three processes a value interleaved; **without `--no-lights`**, so the staging's campfire is in the array and the hits have it to read; the warm flight first, its 552 s holding the resolve's cold compile, never a side; the floors' three looks 26.5, 26.7 and 27.1 GB free physical, 25.8 to 25.9 GB on the card). The bounce's sample runs at one of two levels by process (about 0.78 and 1.03 ms, R323), so it is compared at one level:

| value | span (p95) | resolve | `gi sample` (level) | W |
|---|---|---|---|---|
| off | 17.30 (19.30), 17.43 (19.17), 17.59 (19.17) | 9.88, 10.04, 9.88 | 1.02 (slow), 0.77 (fast), 1.02 (slow) | 394, 398, 395 |
| unshadowed | 18.07 (19.72), 17.25 (18.67), 17.35 (18.59) | 10.20, 10.00, 10.08 | 0.79, 0.79, 0.79 (fast) | 385, 397, 398 |
| shadowed | 17.74 (19.95), 17.85 (19.11), 17.65 (19.57) | 10.01, 10.17, 10.13 | 0.81 (fast), 1.06 (slow), 0.80 (fast) | 396, 393, 395 |

**Shadowed +0.31 ms of span (1.8%) over off's spread of 0.29 between processes: at the edge of what the sitting tells apart; the resolve +0.17 (1.7%) over off's 0.15**; the bounce's sample +0.02 to +0.03 at the fast level and +0.04 at the slow. Unshadowed +0.12 of span (0.7%) is not told apart (its first process's primary rays read 2.30 ms against 1.55 in every other flight); its resolve +0.16. The board's power does not move (393 to 398 W, one 385). **One round with `--no-lights` kept** (as the owner's launchers run; 05:38 to 05:48, off and shadowed, two processes each, the same quiet): span off 17.28, 17.17 and shadowed 17.47, 17.47 (+0.24, 1.4%), the resolve 9.86, 9.88 against 10.20, 9.97 (+0.22), `gi sample` at the slow level 1.01 against 1.02, 1.02, power 400, 399 against 397, 397. **The same cost with the fire out**: the bit is set by what the scene's file names, not by the array `--no-lights` empties, so a launch that puts the lights out still compiles the walk in and pays it at either value on; with the value off it pays nothing. The pictures: in the grove, off reflects only the lamps' globes in the slab, and both values reflect the lamp-lit trunks and leaves, the shadowed a little darker where leaves hide lamps; in `lamp-room` the three are nearly one picture, since the room's walls are matte and the bounce is held by the cache's ratio (R360).

**What is left for a tube**: its `light_sample` at the walk, and in the `shadowed` value a part of
it chosen as a lamp is; its specular form at a polished floor's hit is the resolve's choice (below),
read by the hit through the same function.

### Later, not proposed here

A strip that lights one way (a ribbon: cosine-weighted about a facing axis, the surface-mounted
fixtures of a coffered ceiling) is a degenerate rectangle and belongs with R246's area lights; a
tube's end caps (`ltc_line.fs`'s disks) are a few square centimetres and are left out; the grid's
room and the lamps past 256 are R249's.

## What each stage would cost a pixel (estimates; nothing measured)

The baseline is R86's measurement (renderer.md, "Lamps"): **a point lamp reaching every pixel of a
3840 × 2160 frame costs about 0.065 ms of the resolve under traced shadows** at the owner's
settings — a third its shading (about 0.022 ms), the rest its ray (about 0.043 ms) — and 0.027 ms
under the cascaded maps. R86 flew those on a machine that was not quiet (other processes held 9 to
26% of the CPU), so they are **upper bounds**, and so is every figure below built on them.

| | A point lamp (R86, measured) | A tube, stage 1 (estimate) | What would measure it |
|---|---|---|---|
| Shading, a light at a pixel | `light_sample` and one BSDF: ~0.022 ms a whole 4K screen | The clip, the parts' angles, `K` diffuse closed forms (each two `atan`s and two reciprocals) and `K` LTC integrals (two matrix products and a closed form each), the table's two fetches shared by the pixel: **3 to 6 times a point's at `K` = 4**, 0.07 to 0.13 ms a screen; once with `K` = 1 under the maps | The resolve's median on a fixture of tubes at 4K (a lantern-street variant), three interleaved pairs against main's binary with the watts, the owner's settings |
| Rays | 1 | `K`, 1 to 4 by the angle (**up to 0.17 ms a screen** at 4), never past the cap's 8 a pixel | The same flights, and the frame record's `light_cap_pixels` |
| Registers | — | The branch holds the transformed ends, the line's frame, the parts' running sums and the table's five numbers: **20 to 30 more at its peak**, an estimate; folded away where the constant is 0 | `ENGINE_PIPELINE_STATISTICS=1` on the fixture and on the forest staging ([resolve-cold-compile](resolve-cold-compile.md#what-the-driver-says-the-modules-are)) |
| The compile | — | Every resolve module grows by the branch; each module's slangc peak and seconds | `<stem>.cost` beside the SPIR-V, and `build.shader_pool` |
| Memory | 64 bytes a light in the array | The same 64 bytes; **64 KiB of table** a scene with a tube | The load's statistics |
| The grid's CPU | 0.26 ms at 64 lamps of 8 m (R87) | A capsule's cells grow with its length: a 150 m strip of 15 m reach covers about six times a 30 m sphere's volume; a station's dozen tubes, a few tenths of a millisecond | The frame record's `passes` on the fixture |

So **a tube costs about 0.2 to 0.3 ms of a 4K resolve where it reaches every pixel under traced
shadows**, against the 0.13 ms of the two point lamps a platform pixel is reached by today (a lamp
every 20 m, a reach of 15 m; an upper bound, as above) — **1.5 to 2.3 times the points it
replaces, for a continuous light instead of pools**; and nothing at all in a scene with no tube, which the forest
staging is (one campfire and the moon): its pair is the proof, flown when stage 1 lands.

## What the design makes of the stations

**The numbers G-T79 gives**: 154 lamps over eight stations, at most 24 a station, a lamp every
20 m of platform. **As tubes**: a platform's two strips are two lamps (one a strip, or one each
side of a split the station's plan already has), and a concourse's runs a lamp each — about **6 to
10 lamps a station, 48 to 80 for the eight**, so **74 to 106 of the 256 go back to the streets**
(their room past 256 stays R249's). A platform pixel's walk lists the two strips over it, where it
lists two or three point lamps today; under traced shadows the two strips take the cap's eight rays
between them where both subtend most of the sky, and a concourse fixture beside them is ranked
against them and filled, as the cap does now.

**The light they give, checked by arithmetic** (secondary figures for the targets): a long strip
of 2,000 lm/m 3 m above the floor gives **106 lux under it, 73 lux 2 m aside, 28 lux 5 m aside**
(facing up; a bare T5's 2,260 lm/m at 3.5 m, 103 lux under it) — the 100 to 150 lux a platform is
lit to. The same flux as point lamps every 20 m at the same height gives **356 lux under a lamp
and 18 lux midway**: a twentyfold swing along the platform, the pools of light the gap describes,
which no choice of reach or spacing at 24 a station removes. Each strip's emissive mesh takes the
tube's luminance, `Φℓ / (2π² R)`, so the fixture drawn is as bright as the light it gives.

**What stayed dark until stage 3**: the stations are lit by lamps alone, and the bounce and the
traced reflection read no lamp, so walls lit only by the floor's bounce and every reflection in a
polished floor stayed unlit. R347 lights both hits under `renderer.lights.hits`; the reflection
carries the lamps whole, and the bounce carries them only as far as the cache's ratio to the sky's
harmonics allows (sixteen times the sky's ambient, which at night underground is starlight's:
R360), so with R332 (a closed room underground at midday) it still decides whether the stations
read as lit rooms.

## Choices left to the owner

- **The specular form**, the two side by side (estimates, nothing measured):

  | | Linearly transformed cosines | The representative point |
  |---|---|---|
  | What it needs built | A host tool that fits the 64 × 64 table to the engine's BSDF, the table committed beside it (or built), its upload, the reference's mirror of the table | A closest-point solve between the reflection ray and the segment, and a widened roughness |
  | Shading a light at a pixel | 3 to 6 times a point lamp's at `K` = 4 (the table's fetches once a pixel) | About a point lamp's, and `K` evaluations if the shadow's parts each take one |
  | Memory at launch | 64 KiB a scene with a tube | None |
  | What it gets right | A long tube's highlight as a streak of its length on a smooth floor; additive over the shadow's parts; an error that is a function of roughness and view alone, tabled against quadrature | The highlight's position and its brightness near the lobe's peak |
  | What it loses | A lobe's shape where GGX is not a skewed cosine (grazing views, the smallest roughness); the strip's width after the transform; the end caps | The highlight's length (the lobe is widened every way, not along the tube); the energy, whose normalisation for a long segment no source read states; its constants are unread in a primary source, and it has no second implementation to be held to |

  **The recommendation** is linearly transformed cosines: a platform's polished floor under a
  continuous strip is the case the stations asked for, and only that form draws its highlight as a
  streak; its error can be held to a quadrature of the engine's own BSDF. The representative point
  is the cheaper fallback if the owner judges the streak not worth 64 KiB and three to six times
  the shading. An ADR records the choice when the build starts.
- **`k_max`, the rays a tube may take**: 4 here (a penumbra in five levels, two strips in the cap's
  eight). 8 would give a penumbra in nine levels and let one strip take the whole cap.

**The owner's answers (2026-12-14).** The specular form: linearly transformed cosines. The rays a tube may take: not chosen on paper; the count is built as a setting, and four and eight are both looked at and measured, "we'll need to see how both look and perform".
