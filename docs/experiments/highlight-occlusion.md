# An indirect highlight that respects creases and the direction it reflects

Roadmap R458, the grounding and a first stage (2026-12-24): sources read, forms derived and checked by
small sums outside the engine. **The code beside it is built and its cases pass, the two that need a card
on one since 2026-12-27; no picture has been judged.** It is off by default (`renderer.ambient.highlight`;
`along_lobe` is this page's form, `horizon` [R539's](highlight-horizon.md#the-form-in-single-precision)).

Today the resolve multiplies the whole indirect term by one occlusion value, and gives a rough
highlight the ambient at the surface's normal. Both are right for the diffuse part and wrong for the
highlight. A highlight comes from a lobe of directions round the reflected view: at the foot of a wall
it should take the floor's light and not the sky's, and a crease should take all of it from one side
and almost none from another.

**The two forms chosen**, with roughness squared as α, n·v as v, and the map's value as A:

- **where the lobe looks**: D = normalize(lerp(R, N, α)), R the mirrored view and N the normal;
- **the share of the lobe that is open**: S = lerp(M(c) / M(0), T(c) / T(0), α), c = √(1 − A), where M
  and T are the two closed forms below.

Against the engine's own lobe, summed, S is wrong by 0.071 root mean square on a metal where the map's
own value is wrong by 0.163, and the whole highlight under a two-tone sky and ground is wrong by 0.083
where today's is wrong by 0.237. Neither form holds a fitted number.

## What the tree has

- `visibility_resolve.slang` takes one ambient, at the shading normal, for the diffuse and the
  specular share alike, and multiplies their sum by the occlusion map
  ([texture](../subsystems/texture.md#occlusion)). The specular share is `brdf_env_specular_of`: the
  lobe's reflectance of a uniform surrounding, which already leaves out what the lobe loses under the
  horizon.
- Smooth surfaces are another matter: under roughness 0.20 a traced frame sends a ray along the
  mirrored view (R71), and the map does not darken what the ray saw. This page is about the rest, and
  about the light that ray fades to between roughness 0.10 and 0.20: with the switch on that is the
  light along D times S, as it is just past the fade. Left at the normal it would step there, on a level
  floor under a sky of 1 and a ground of 0.2, from 1 to 0.81 at n·v 0.5; left without S it would step
  under a map, at n·v 0.2 and A 0.9, from 1 to 0.11 of the highlight.
- Nothing stores which way a material's relief is open. The occlusion map is one number a texel, and
  the material generator writes none: it darkens the base colour in hollows instead
  ([matgen](../subsystems/matgen.md), "Hollows").

## Sources

Equations and findings are taken; no listing was followed and no table or figure copied. "Read" means
the page's or the PDF's own text.

| Source | Read | Terms stated | What it gives |
|---|---|---|---|
| Jiménez, Wu, Pesce, Jarabo 2016, "Practical Realtime Strategies for Accurate Indirect Occlusion", the technical memo on the first author's site | the PDF's text | a copyright line on its figures, no licence | specular occlusion defined; the visible cone; what is measured |
| Oat, Sander 2007, "Ambient Aperture Lighting", on the second author's university page | the PDF's text | none seen | the area where two spherical caps meet, exact and by a smooth step |
| Mazonka 2012, "Solid Angle of Conical Surfaces, Polyhedral Cones, and Intersecting Spherical Caps", arXiv:1205.1396 | the PDF's text | arXiv's own licence to distribute, no other | the same area, exact |
| Heidrich, Daubert, Kautz, Seidel 2000, "Illuminating Micro Geometry Based on Precomputed Visibility", on an author's site | the PDF's text | none found by a search of the text | small relief shadowing itself |
| Dupuy, Benyoub 2023, "Sampling Visible GGX Normals with Spherical Caps", arXiv:2306.05044 | the PDF's text | CC BY | a hemispherical mirror sends parallel light evenly into a cap |

**Not read**, and nothing here rests on them: Klehm and others 2011 on bent normals and cones (its
hosts refused or did not answer), Max 1988 and Sloan and Cohen 2000 on horizon maps, and Dupuy, Heitz
and Belcour 2017 on a cap's sum under a distribution of normals.

### What is published about occluding a lobe

**Jiménez and others split the highlight as the engine already splits it**: the light prefiltered, the
lobe's reflectance, and between them the share of the lobe that is visible, weighed by the lobe itself.
Under a constant surrounding the split is exact. They take what is visible to be a cone about the bent
normal. For an occlusion weighed by the cosine its half-angle has cosine **√(1 − A)**; for an evenly
weighed one it is 1 − A. They give two ways to the share:

- the lobe as a cone too, its half-angle's cosine 0.01^(α²/2), a constant they fitted to a Monte Carlo
  sum, and the share the ratio of two caps' common area to the lobe's;
- the lobe itself summed against the cone into a table of 32³ or 32⁴ entries, by the angle between the
  axis and the reflection, the opening, the roughness and, in four dimensions, the view.

They report the table close to their Monte Carlo sum, with small differences at grazing views, and
that taking the bent normal to be the normal, which drops a dimension, costs little. That is the case
here, where the map has no direction.

**Oat and Sander** store an average visible direction and a cone at each point, and light it by the
area the cone shares with the light's cap. The exact area needs inverse cosines. Their smooth step
between the full overlap and none is 77 % faster on the card they used.

**On small relief**, Heidrich and others fit an ellipse to the open directions of every texel, laid on
the tangent plane, in six numbers over two textures, and test the light against it. The older horizon
map keeps a height angle for each of eight directions, as they describe it. Either is what a later
stage's "open direction" could be; both cost a texture read, and both answer for the sun as well as for
the highlight.

## The forms

The published table would do. It is a texture to build, bind and keep in step with the engine's lobe,
and one more read at every pixel. The same two integrals close at both ends of the roughness, so none
is needed. What follows is derived here from `brdf.slang`; the sources above gave the cone and the
split.

**The opening in slopes.** Write the half vector as (x, y, 1) up to length, with the view in the plane
of x. The light's cosine is then n·l = 2 (sx + v) / (1 + x² + y²) − v, s being the view's sine. The
condition n·l ≥ c is a quadratic with equal coefficients on x² and y². So it is a **disc**, exactly:

- centre s / (c + v) along x, radius √(1 − c²) / (c + v).

GGX's normals have slopes of density α² / (π (α² + x² + y²)²), and that density sums over a disc in
closed form. With d the centre's distance and p the radius:

- M = ½ (1 − m / √(m² + 4 α² p²)), m = α² + d² − p².

Here d² − p² is (c − v) / (c + v), and is written so in the code. At the horizon and a grazing view d²
and p² are both near 1 / v², 10⁸ at the clamped n·v, and a float loses their difference.

M(c) / M(0) is the share, each normal weighed by its number alone. That is right for a smooth lobe,
whose other factors hardly change across it, and wrong for a rough one.

**The rough limit.** At α = 1 the density of normals is constant and the lobe's visibility term is ½ /
(n·l + v). The lobe times the cosine is then n·l / (n·l + v), up to a constant, and does not depend on
the azimuth:

- T(c) = ∫ from c to 1 of l / (l + v) dl = (1 − c) − v ln((1 + v) / (c + v)).

T(0) is the closed form R386 holds its own quadrature to ([the page](brdf-energy-fit.md)).

**The direction** follows from the same two ends. As α goes to 0 the lobe is the mirror's. At α = 1 it
is the function of n·l just written, the same all round the normal, so its mean is the normal and not
near it.

**One weight joins the ends**, α, for the direction and the share alike. The roughness itself, α (2 − α)
and each of those scaled by the part of the highlight that is not Fresnel's rise were tried against the
sums; none moved the root mean square by more than about 0.01, so the plain one stands.

**Exact where it must be.** A = 1 gives 1, by a branch, since a card's x / x need not be 1: a material
with no map loses nothing. A = 0 gives 0. S rises with A throughout.

It costs two square roots, two logarithms and four divisions, and the ambient read twice more: along D,
and once at the normal without the bounce, because what the bounce's cache let through is kept as a
ratio of the two, as foliage's back is. A material with an occlusion map has it read a second time,
since the light a mirror ray fades to is wanted before the first.

## What the forms are worth

The engine's lobe was summed over a stratified grid of half vectors, 40 by 40 over half a turn, for
roughness 0.3 to 1, n·v 0.1 to 0.95 and A 0.1 to 0.9: 245 cells. Each entry is the root mean square and
the worst error in the open share. The sums were made by a script outside the tree. The same grid is a
test (`highlight_occlusion_tests.cpp`) whose bounds are these figures and a little, and its
first run gave the same figures.

| Form | F0 1 | F0 0.5 | F0 0.2 | F0 0.04 |
|---|---:|---:|---:|---:|
| the map's own value, as today | 0.163, 0.603 | 0.172, 0.627 | 0.191, 0.677 | 0.238, 0.738 |
| two caps about R, the published constant | 0.137, 0.472 | 0.125, 0.417 | 0.102, 0.317 | 0.060, 0.213 |
| two caps about D | 0.091, 0.277 | 0.088, 0.254 | 0.090, 0.254 | 0.129, 0.313 |
| the slopes' disc alone | 0.111, 0.315 | 0.100, 0.267 | 0.080, 0.188 | 0.049, 0.184 |
| **the form above** | **0.071, 0.237** | **0.060, 0.189** | **0.044, 0.111** | **0.055, 0.162** |

The worst cell on a metal is roughness 0.5, n·v 0.1, A 0.9: a nearly open hollow seen from the side,
where the form takes too much.

**The direction**, on a metal, against the lobe's mean: 6.5 degrees root mean square and 18.7 at worst.
The normal is 36 degrees out and the mirrored view 36. Fresnel is left out, and on a dielectric it
drags the lobe towards the horizon: 11 degrees, and 37 at the worst, on a fully rough surface at n·v
0.1.

**The whole highlight.** The lobe was then summed under a sky of 1 and a ground of 0.2, with the surface
turned five ways to the horizon, at four roughnesses and three views:

| | today, rms and worst | the forms, rms and worst |
|---|---:|---:|
| open (A 1) | 0.237, 0.578 | 0.083, 0.283 |
| half shut (A 0.5) | 0.186, 0.481 | 0.079, 0.180 |

So a material with no occlusion map gains the most.

**On the card.** The f32 forms are bounded at 2·10⁻⁵ from the doubles. The error is largest for the
smoothest lobe, whose share changes 1 / (4α) as fast as the opening's cosine. That is far under half a
display code, so the resolve is expected to meet `brdf_reference.h` within the 2 of 255 every other
shading case is held to. `highlight_resolve_tests.cpp` asks it, and `highlight_fade_tests.cpp` asks it
of a traced pixel at the end of R71's fade and of its neighbour past it, where the shader and the
reference should agree within one code by the formulas. Both ran on a card on 2026-12-27, and the worst pixel is
1 of 255 from the reference in each.

## What is left out

- **The ambient is a cosine's.** Every read is of light already spread over a cosine lobe, wider than
  the highlight's below full roughness, so a sharp horizon in a smooth highlight is too soft. This is
  most of what is left in the last table. The lobe's mean vector, at n·v 0.5, is 0.97 long at roughness
  0.3, 0.84 at 0.5 and 0.61 at 1, where a cosine lobe's is ⅔. The same harmonics would sharpen with a
  narrower lobe's constants, and no second set as this said before 2026-12-27, but the engine keeps too
  few orders of them for these widths ([R539's page](highlight-horizon.md#what-is-known)), whose stage
  takes the horizon in closed form.
- **The bounce's share is the normal's.** The cache is read once, at the normal, and its ratio scales
  the light along D. A wall's bounce on the reflected side is not seen. Where the bounce lifts a dark
  side, the ratio is over one, and a lobe that leans to the sky takes the sky times that: an underside
  over a bright floor, seen at a grazing view, can come out too bright.
- **What R71's ray saw is not darkened by the map**, as before: only the light it fades to is. So a
  crease comes back over the fade, from none of it at roughness 0.10 to all of it at 0.20, with no step
  at either end. With the switch off the highlight steps at 0.20, from the whole of it to A times it:
  to 0.90 where A is 0.9.
- **The opening has no direction.** The cone stands on the shading normal, so a crease open to the left
  and one open to the right are the same. With an axis b in place of the normal the region in slopes
  becomes an ellipse, 2 (sx + v)(b · (x, y, 1)) ≥ (c + b · v)(1 + x² + y²), with no sum this simple; the
  cone turned to the normal's frame, or the published table, are the ways on.
- **A card of a sward under its own law** (G305) keeps what it does: its lobe is its blades'.
- **A hit seen in a reflection, and the reference path tracer**, are unchanged. The path tracer applies
  no occlusion map: it traces what it can see, and a crease that is only in a map is not there to trace.
  Judging this against it needs the crease as geometry (R98).

## What comes after

1. **This stage run and seen**: the cases, then a deep-jointed set and a room of rough metal at native
   3840x2160 with traced primaries, shadows and the bounce, reconstruction and accumulation off, and the
   resolve's time with the switch both ways.
2. **The open direction from a height map**, the generator's or an imported one: an axis and an opening
   a texel, in a texture of its own, with the generator's darkening of hollows off where it is on.
3. **The sun missing a deep crease** by the same read, as Heidrich and others test a light against a
   texel's ellipse. A shadow ray cannot see relief that is only in a map.
