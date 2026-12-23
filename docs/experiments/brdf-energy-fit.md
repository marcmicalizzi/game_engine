# What the engine's specular lobe returns, and a fit of it

Roadmap R386, first stage (written 2026-12-22; built, run and fitted 2026-12-23). **A closed form of
19 numbers meets the ruled bound**: at most 1.55 display codes over its integral for lamps and 1.24
for the sky, and never under it by more than the integral's own error. Clang and GCC on Linux print
the same digits; MSVC has not run it. It follows
[brdf energy grounding](brdf-energy-grounding.md) (R238), which found where the surface model gains
and loses light and which remedies are published. This page is the one number pair every remedy
needs: how much of the light that reaches it the engine's **own** lobe returns.

The code is `domain/gfx/tests/energy_fit.h` and its cases, `energy_fit_tests.cpp`. Nothing the
engine draws changes, and no engine target compiles a new line.

## What is integrated

The lobe as `domain/gfx/tests/brdf_reference.h` writes it: GGX, Smith height-correlated visibility,
Schlick's Fresnel. For a view at cosine x = n·v its directional albedo splits in two (the split sum):

E = F0 A + F90 B = F0 E1 + (F90 − F0) B, with E1 = A + B.

- **E1** is what a white metal's lobe returns of the light that arrives.
- **B** is the part that comes by Schlick's fifth power and does not scale with F0.

Both are fitted, and not A and B, because 0 ≤ F0 ≤ F90 makes both weights non-negative: two fits
that are never under their integrals give an E that is never under its own for **any** reflectance a
material declares. The hemisphere average, Eavg = 2 ∫ E1 x dx, is integrated and fitted beside them.

### The quadrature

Half vectors, dω_l = 4 (v·h) dω_h, against the density D(h) (n·h). Stretching the hemisphere by α
turns that density into the cosine's, 2z dz in the stretched height z. Against it the lobe is worth
4 (v·h)(n·l) V / (n·h), which grows as 1/(n·h) toward the horizon; the 2z cancels the growth, and
z = w² puts samples where a smooth lobe seen at grazing changes. The table's grid is 128 heights by
64 turns over half a circle.

**Its stated error is 5·10⁻⁴** (`k_integral_error`), chosen by argument. Cases require it three ways,
and it holds: the closed form is met to 3.2·10⁻⁴ and doubling the grid moves no cell by more than
2.2·10⁻⁴.

1. **Closed forms at roughness 1.** There D is the constant 1/π and V is 0.5/(n·l + n·v), so
   E1(x) = ∫₀¹ l/(l + x) dl = **1 − x ln((1 + x)/x)**, and Eavg = **4/3 (1 − ln 2)** = 0.4091. Face on
   that is 1 − ln 2 = 0.3069. Derived here; they need no source.
2. **Twice the resolution both ways** may move no cell of a 5 × 5 set, edges included, by more than
   half the stated error. A midpoint rule's error falls at least twofold when its step halves, so what is
   left after the table's grid is at most twice the change.
3. **A second quadrature**, over the visible normals, where a white lobe is worth G2/G1. It shares no
   change of variable with the first, and is allowed four times the error for its own grid's.

If a check fails the grid is made finer. The bound is not widened. No table is committed: the cases
integrate when they run, so no byte of this depends on a toolchain.

### Two corrections to the earlier page's numbers

- **Grazing at roughness 1.** The closed form gives 0.9538 at n·v 0.01 and 0.8478 at 0.05, where the
  earlier table has 0.949 and 0.851. Its grid is uniform in the density's own variable, where the
  1/(n·h) growth converges slowly. The other six columns of that row agree to the third decimal.
- **The average at roughness 0.1.** The earlier page says 0.998. The trapezoid over its own row of
  E1 gives 0.9994.

Neither moves a conclusion of that page.

### The floor under D

`d_ggx`, in the shader and in the reference, holds its denominator at 10⁻⁹ or more. The denominator's
own least value is π α⁴, which is under 10⁻⁹ **below roughness 0.065**, so there the floor is not a
guard against zero: it cuts the peak off the lobe. At the roughness floor, 0.045, D stops at 4,100
where GGX reaches 77,600, and face on the drawn lobe returns, by hand, (1 − 0.770) + 0.177 = **0.41**
of the light and not 1.00. For any roughness under 0.065 that sum is s (2 − s) with
s = (roughness/0.065)⁴: 0.58 at 0.05, 0.76 at 0.055, 0.92 at 0.06. The earlier integration divided D
out before it was evaluated and did not see it.

The fit is made to the **whole** lobe, the larger of the two, so it stays one-sided for the drawn
one. A case holds the hand figure (0.4069 integrated, 0.4069 by hand). Whether the floor should be lower is a question about the lighting
model, which this stage does not touch: it is roadmap R437.

## The form

With y = α = r², r the roughness and a = √x:

- 1 − E1 = x y² P / (x³ + y² Q)
- B = E1 W⁵, W = ((1 − x) V + y² N) / (V + y² D), V = y + v x + u a r
- 1 − Eavg = y² (c0 + c1 r + c2 y) / (1 + g0 r + g1 y)

Four choices of terms were fitted. **The fourth is the one kept** (`k_fit`):

| | First | Second | Third | Fourth, kept |
|---|---|---|---|---|
| P | 1, x, y, a y, y², a y² | those and x y, x y² | as the second | 1, y, a y, y², a y², x y |
| Q | y, y², a r, a r y, x y | those and x, x a r | as the second | y, a r y, x |
| N | 1, x, y, x y | those and r | 1, x, y, a, a y | 1, y, r, a r |
| D | 1, x, y, x y | those and r | 1, x, y, a, a y | 1, x, y, a r |
| u a r in V | no | no | yes | yes |
| Numbers a pixel | 20 | 26 | 27 | 19 |

**Why this shape.** What the integral does at its edges is built in, so no coefficient has to find it:

- **At roughness zero nothing is lost**: E1 is exactly 1 and B the mirror's (1 − x)⁵, whatever the
  coefficients, as long as v is not zero.
- **Well above the lobe's width** the loss goes as y²/x², the slope of Smith's masking for a small α.
- **At grazing** the loss goes to zero with x. At roughness 1 it is x ln(1 + 1/x), whose logarithm
  the √x terms follow.
- **Near the corner**, x and y both small, the loss is a function of x/y alone.

The last is the test of the shape, and it can be read off the earlier page's rounded table by hand.
With t = x/y, one curve of three round numbers, 0.7 t / (t³ + 4.9 √t + 0.1), against the
table's 1 − E1:

| roughness | n·v | t | curve | table |
|---|---|---|---|---|
| 0.045 | 0.01 | 4.9 | 0.026 | 0.027 |
| 0.1 | 0.01 | 1 | 0.117 | 0.118 |
| 0.1 | 0.05 | 5 | 0.026 | 0.026 |
| 0.25 | 0.01 | 0.16 | 0.054 | 0.052 |
| 0.25 | 0.05 | 0.8 | 0.112 | 0.115 |
| 0.25 | 0.1 | 1.6 | 0.108 | 0.108 |
| 0.25 | 0.25 | 4 | 0.038 | 0.039 |
| 0.25 | 0.5 | 8 | 0.011 | 0.011 |

Those three numbers are evidence for the shape and **not coefficients**: past roughness 0.25 the loss
is larger than the curve's, by about 5.9 times at roughness 1 face on, which is what the rest of P and
Q are for.

**Why B is a fifth power of a ratio.** B weighs the lobe by (1 − v·h)⁵, and a rough lobe's half
vectors are tilted away from the normal. So B does not fall as (1 − x)⁵ and is not zero face on. The
first text of this page wrote B as E1 (1 − x)⁵ times a ratio. Integrated by hand on a coarse grid, B is
2.1, 5.3 and 38 times E1 (1 − x)⁵ at roughness 0.5 and n·v 0.7, 0.8 and 0.9. That ratio could follow
only by growing a pole there. The fifth root of B/E1, a mean of 1 − v·h, is nearly a straight line in
n·v instead: at roughness 1 it is 0.54, 0.50, 0.43, 0.37, 0.30, 0.22 and 0.16 at n·v 0.01, 0.1, 0.3,
0.5, 0.7, 0.9 and 1. W is that root, equal to 1 − x at roughness zero.

**Why not a ratio of two full quadratics in x and y**, the cheapest published shape and the first
proposed for this row. It has nothing that makes it 1 at roughness zero, and it cannot fall as y²/x²
above the lobe's width and as x/y below it with two quadratics that must also serve roughness 1. The
published one shows both: against the earlier table it is 0.079 under at roughness 0.045, n·v 0.1,
where the lobe loses nothing, and 0.102 over at roughness 0.1, n·v 0.01, in the dip. It also takes
34 numbers.

**The cost, estimated from the formulas; no compiler was asked.** Multiplies and adds, a fused pair
counted as one, for E1 and B together:

| | Operations | Numbers | Reads |
|---|---:|---:|---:|
| The fit drawn today (`brdf_env_fit`) | about 12, an exponential in them | 11 | 0 |
| The first form | about 40, two divides and a square root in them | 20 | 0 |
| The second form | about 46, the same | 26 | 0 |
| The third form | about 47, the same | 27 | 0 |
| **The fourth form, kept** | about 37, the same | 19 | 0 |
| A ratio of two full quadratics | about 45 | 34 | 0 |
| The earlier page's 35-term form | about 75 | 35 | 0 |
| The 32 × 32 table | about 8 | 0 | 1, dependent |

So the form kept is the cheapest of the four, and the nearest for the sky; for the lamps the third is
half a code nearer, at eight more numbers. The table is not needed: it would have cost a dependent
read on every pixel. The average adds nothing: no shading reads it.

### What each form reached

Taken 2026-12-23 from the skipped case below, on the 33 × 33 grid the fit is judged on. Clang 18 in
`linux-clang-debug` and GCC 13 in `linux-gcc-release` print these to the same nine digits. "Over" is
the fit above its integral, which is what the bound holds; "under" is the other side, where the
integral's own error, 5·10⁻⁴ of albedo, is the limit.

| Form | Lamps, most over | Sky, most over | Lamps, most under | Sky, most under | Under, albedo (E1, B) | |
|---|---|---|---|---|---|---|
| First | 6.91 at roughness 0.88, n·v 1 | 6.50 at 0.075, 0.0106 | 0.054 at 1, 0.88 | 0.148 at 1, 0.0001 | 3.6·10⁻⁴, 3.5·10⁻⁴ | misses |
| Second | 1.03 at 0.46, 0.477 | **2.36** at 0.075, 0.0017 | 0.054 at 1, 1 | 0.115 at 0.25, 0.71 | 3.5·10⁻⁴, 1.8·10⁻⁴ | misses |
| Third | 1.03 at 0.46, 0.477 | 1.82 at 0.075, 0.0001 | 0.054 at 1, 1 | 0.073 at 0.16, 0.57 | 3.5·10⁻⁴, 2.9·10⁻⁴ | meets |
| **Fourth** | **1.55** at 0.58, 1 | **1.24** at 0.075, 0.0001 | 0.054 at 0.73, 0.66 | 0.049 at 0.13, 0.48 | 3.7·10⁻⁴, 1.2·10⁻⁴ | **meets** |

### What the second lacked

Its error for the sky, in codes over, at every fourth line of the grid:

| roughness \ n·v | 0.0001 | 0.018 | 0.066 | 0.145 | 0.255 | 0.395 | 0.566 | 0.768 | 1 |
|---|---|---|---|---|---|---|---|---|---|
| 0.045 | 1.41 | 0.04 | 0.01 | 0.01 | 0.01 | 0.00 | 0.00 | 0.00 | 0.00 |
| 0.164 | 0.14 | 1.41 | 0.05 | 0.12 | 0.25 | 0.12 | −0.06 | −0.04 | 0.00 |
| 0.284 | 0.84 | 1.60 | 1.14 | 0.80 | 1.27 | 1.03 | 0.22 | −0.11 | 0.00 |
| 0.403 | 2.23 | 2.15 | 1.96 | 1.40 | 1.56 | 1.78 | 0.98 | 0.06 | −0.01 |
| 0.523 | 1.89 | 1.60 | 1.20 | 0.77 | 0.63 | 0.96 | 1.03 | 0.44 | 0.02 |
| 0.642 | 0.80 | 0.65 | 0.34 | 0.06 | −0.02 | 0.20 | 0.55 | 0.54 | 0.18 |
| 0.761 | 0.08 | 0.27 | 0.27 | 0.26 | 0.23 | 0.31 | 0.45 | 0.49 | 0.35 |
| 0.881 | −0.05 | 0.51 | 0.85 | 1.01 | 0.93 | 0.85 | 0.73 | 0.57 | 0.38 |
| 1 | 0.15 | 1.04 | 1.62 | 1.77 | 1.55 | 1.21 | 0.94 | 0.69 | 0.30 |

The 2.36 is on a smooth surface at grazing, roughness 0.075 and n·v 0.0017, in the corner where x and
y are both small, and a second hump of 2.2 stands at grazing round roughness 0.4. The lamps, which read
E1 alone, are 1.03 off at worst, so what is missing is in W, B's fifth root, and not in E1.

In the corner 1 − W is y times a function of t = x/y, as the loss is. The second form leaves that
function as t + k/(1 + v t): one number v to bend it, and no √t, though E1's own ratio has one (the
a r in Q). The term it lacks is therefore the one that is √t in the corner: **a r = y √t, added to V**.
The third form is the second with that, and with a and a y in place of x y and r in N and D, so
that √x can serve along the grazing edge as well. It meets the bound at 1.82.

**The fourth** chooses the terms again, now that V has its a r. Subsets of the terms were fitted, E1's
and W's apart, by a throwaway program outside the tree that called this header's integral; its figures
are not quoted. It ranked them on the fitting grid and also printed the leading ones' readings on the
judging grid and on one of 101 × 101, so the judging grid was not unseen when the form was picked.
Points between its nodes were read afterwards: the 97 × 97 grid below, and, by an independent reader
with an integral and an evaluator of its own, 193 × 193 and 60,000 random points, at worst 1.54 codes
over for the lamps and 1.31 for the sky (the reader's figures, not a committed case's). Six of E1's
fifteen numbers buy half a code between them, and N and D do better with different terms than with
the same ones. Its N and D are not a part of the third's (they take r and a r where the third takes a
and a y), so being nearer for the sky with fewer numbers is no contradiction.

**Its denominators cannot reach zero**, which the forms before it could only be checked for. E1's has
every coefficient of Q positive. W's V has u² = 0.19 under 4 v = 4.7, and D's one negative term is
64.0 a r = 64.0 √(x y), under 2 √(19.8 · 78.3) √(x y) = 78.7 √(x y), which its x and y terms give. W stays between 0 and 1 too. N is least at a = 1, where
17.6 − 35.1 r + 29.6 r² has no root. And 1 − W is x V + y² (D − N) over the denominator, where D − N,
4.07 + 19.8 a² + 48.7 r² − 7.15 r − 21.8 a r, is a positive definite form in 1, a and r.

**The margin.** 0.45 code for the lamps and 0.76 for the sky. At thrice the grid's density, 97 × 97,
the same coefficients read 1.55 and 1.30 codes over and 3.7·10⁻⁴ and 1.5·10⁻⁴ under, so the bound
holds between the points too. The one-sided check is the nearer: 1.3·10⁻⁴ of its 5·10⁻⁴ is left, and
that is about a thousand times the last digit of a 32-bit float at 1, in which the fit is read.

### The average

The multiplier R386 draws (below) needs E1 at the view and nothing else, so the average is not on any
pixel's path. It is here because the reciprocal alternative, a second lobe after Kulla and Conty,
divides by 1 − Eavg, and a comparison of the two forms needs it. Its fit is at most 0.03 of a code off.

## How the fit is made

By the engine's own C++, once, in a case that is skipped by default: `brdf energy: the fitter prints
its coefficients`. The repository takes no Python, and a number whose maker is not in the tree cannot
be made again.

1. The integral on a 40 × 40 grid, even in roughness and in √x, edges included.
2. Each ratio multiplied out, which makes it linear in its coefficients, and solved by least squares
   40 times, dividing each time by the last denominator. For B it is W that is fitted, its error
   weighed by what it is worth in B.
3. From the sixth round, points where the last fit is under the integral weigh more and more, and so,
   more slowly, do those near the bound over it. That makes the fit one-sided where it has to be and
   evens its largest errors out. Lifting it everywhere by its largest error, as the earlier page did,
   costs a white dielectric a few per cent at every angle. A point under by less than a quarter of the
   integral's own error is left alone: pressing one the form cannot lift drives a denominator to zero.
4. Of all rounds, the best that is one-sided and has no pole on a 257 × 257 grid is kept, and printed
   for all four forms ready to paste, each with whether it meets the bound and a map of where it is
   off.

It is judged on another grid, 33 × 33, which has only the corners in common with the first. The
pasted set is then read again by the cases that run every time, which is what holds it.

## How near the fit has to be

**Ruled 2026-12-22.** The bound is **two display codes of 255 of returned energy, everywhere on the
grid**, the tolerance the shading tests hold the GPU to, taken where each use of the fit shows most.
It is never widened to pass, and it was not: the first two forms miss it and are not used.

- **Lamps.** The specular lobe is multiplied by 1 + F0 (1/E1′ − 1), E1′ the fit. A white metal then
  returns E1/E1′ of the light, so an error e of the fit costs **e/E1** of the lobe: at roughness 1
  face on, where E1 is 0.307, 3.3 times the error. Two codes under white are 1.7 % of linear light, so
  the fit may be over by 1.7 % of E1: 0.005 there, 0.017 where little is lost.
- **The sky.** There the fit is the reflectance itself, and the bound is read on a black dielectric,
  F0 0.04 and F90 1, whose reflection is all there is to see. At roughness 1 face on it reflects
  1.2 %, and two codes are 0.0016.

**A lower F0 shows more, and the bound is not read there.** It is read at F0 0.04, as it was before
any form was fitted. With F90 1 the skipped case prints, for the form kept, 1.24 codes over at F0
0.04, 1.43 at 0.02, 1.67 at 0.01 and **2.08 at 0** (roughness 1, n·v 0.255), which is past two; the
third form reads 1.82, 2.05, 2.56 and 6.33. F0 0 with F90 1 is a surface whose index of refraction is
1. Whether the ruling is meant to cover it is asked and not answered here, and nothing was fitted
again for it.

A fixed 0.01 or 0.02 of albedo, proposed first, would be 4 to 7 codes on a rough white metal.

Under the integral the fit may be by the integral's own error and no more.

## Nothing returns more than it receives

Primes are the fit. c = 1/E1′ − 1 is never negative.

- **White metal**: E1/E1′ ≤ 1.
- **Any F0, F90 = 1**: (1 + c F0)(F0 A + B) is convex in F0, so it is under the line between its
  ends, B ≤ 1 at F0 = 0 and E1/E1′ ≤ 1 at F0 = 1.
- **Dielectric over a diffuse base a ≤ 1**, k = 1 + Fd c: k E + a (1 − k E′) ≤ 1, since E′ ≥ E.

A partial metal that also declares an F90 under 1 is **not** covered by that argument. The case holds
the sum at every point of the table over seven reflectances, three F90, four bases and five metallic
values, that corner by a check of its own, and prints the least a white metal and a white dielectric
return. The slack it allows is 0.002: the integral's error over 0.307. With the fourth form the most
returned is 1.0005 (1.0003 in that corner), a white metal returns at least 0.987 and a white
dielectric at least 0.990.

It is a furnace by arithmetic: both corrections depend on the view alone, so they come out of the
integral over the light. The furnace over the drawn `eval` belongs to the stage that changes it.

## One form for every light

The model this feeds, behind `renderer.brdf.energy` and off by default, uses **the same multiplier for
lamps and for the hemisphere**. The earlier page recommended Fdez-Agüera's split for the hemisphere
"so the ambient and the lights agree". They agree only on white. On a mid-grey metal (F0 0.5) at
roughness 1 face on, by arithmetic from the earlier table, the split returns 0.24 from a white sky
where the multiplier returns 0.33 of the same light from lamps. The split is dropped.

## Sources

| Source | How far it was read | Taken |
|---|---|---|
| `brdf_reference.h`, `brdf.slang` | whole lobe | the formulas integrated |
| [brdf energy grounding](brdf-energy-grounding.md) and what it cites | whole | its table, by hand, for the shape; the forms of the compensations |
| MaterialX's shader library, `mx_microfacet_specular.glsl` (Apache-2.0) | its text, 2026-12-22 | the shape judged above; **none of its coefficients**, and it states no error |
| Sforza and Pellacini, "Numerical approximations for energy preserving microfacet models", Computers & Graphics 114, 2023 | the abstract | that cubic ratios of 19 numbers have been fitted to such an albedo; it gives no error |
| Turquin 2019; Kulla and Conty 2017; Fdez-Agüera 2019; Sforza and Pellacini 2022 | **not read: PDF only, known through other accounts** | the forms named above |

This stage rests on none of the last row: it integrates the engine's own lobe. **Those four are owed**
before the page of the model itself is final: read at first hand, or said there to be secondary.

## What is owed

- **MSVC.** The coefficients in `k_fit` were made on Linux. The five cases that read them have to
  pass there too, and the skipped fitter case has to print the fourth form's again. What it printed
  here, to be met: lamps 1.54809804 and sky 1.23902941 codes over, 0.000365874409 (E1) and
  0.000117560639 (B) under, on the judging grid. A difference in the last digits is a finding about
  the C library's `cos` and `pow` and not a failure, as long as the cases pass; `k_fit` is then left.
- The test's seconds on the machine that keeps `cmake/test-costs.txt` (`R386_PIN_OWED` there). Here,
  beside other builds, the cases that run every time take about half a second in a debug build.
- Everything about the drawn model: its cost, its registers, its pictures.
