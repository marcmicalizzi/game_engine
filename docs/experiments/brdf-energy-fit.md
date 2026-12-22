# What the engine's specular lobe returns, and a fit of it

Roadmap R386, first stage (2026-12-22). **Written as text: nothing here has been built or run, and
the fit's coefficients are owed** (`R386_FIT_OWED`). It follows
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

**Its stated error is 5·10⁻⁴** (`k_integral_error`), chosen by argument and not yet run. Cases require
it three ways:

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
  E1 gives 0.9994. The case prints the new one.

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
one. A case holds the hand figure. Whether the floor should be lower is a question about the lighting
model, which this stage does not touch: it is roadmap R437.

## The form

With y = α = r², r the roughness and a = √x:

- 1 − E1 = x y² P / (x³ + y² Q)
- B = E1 W⁵, W = ((1 − x) V + y² N) / (V + y² D), V = y + v x
- 1 − Eavg = y² (c0 + c1 r + c2 y) / (1 + g0 r + g1 y)

| | First form | Added by the second |
|---|---|---|
| P | 1, x, y, a y, y², a y² | x y, x y² |
| Q | y, y², a r, a r y, x y | x, x a r |
| N and D, each | 1, x, y, x y | r |
| Numbers a pixel | 20, with v | 26 |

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
| A ratio of two full quadratics | about 45 | 34 | 0 |
| The earlier page's 35-term form | about 75 | 35 | 0 |
| The 32 × 32 table | about 8 | 0 | 1, dependent |

So the second form is the dearer of the two and is taken only for its accuracy. The average adds
nothing: no shading reads it.

**Whether either form meets the bound below is not known.** A trial by hand, the integral on a coarse
grid and the fit at 108 points of it, left the first form about 3.4 codes over on E1 and 3.6 on B, and
the second about 0.9 and 1.7. That says to expect the second. It is not a result: the case's own
reading is. If the second misses too, the fallback is the 32 × 32 table, which costs a dependent
read, and the row holds for a decision first.

### The average

The multiplier R386 draws (below) needs E1 at the view and nothing else, so the average is not on any
pixel's path. It is here because the reciprocal alternative, a second lobe after Kulla and Conty,
divides by 1 − Eavg, and a comparison of the two forms needs it.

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
   for both forms ready to paste, each with whether it meets the bound.

It is judged on another grid, 33 × 33, which has only the corners in common with the first.

## How near the fit has to be

**Ruled 2026-12-22.** The bound is **two display codes of 255 of returned energy, everywhere on the
grid**, the tolerance the shading tests hold the GPU to, taken where each use of the fit shows most.
It is never widened to pass: if neither form meets it, the best each reached is written here and the
row holds for a ruling.

- **Lamps.** The specular lobe is multiplied by 1 + F0 (1/E1′ − 1), E1′ the fit. A white metal then
  returns E1/E1′ of the light, so an error e of the fit costs **e/E1** of the lobe: at roughness 1
  face on, where E1 is 0.307, 3.3 times the error. Two codes under white are 1.7 % of linear light, so
  the fit may be over by 1.7 % of E1: 0.005 there, 0.017 where little is lost.
- **The sky.** There the fit is the reflectance itself, and an error shows most on a black dielectric,
  whose reflection is all there is to see. At roughness 1 face on it reflects 1.2 %, and two codes
  are 0.0016.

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
return. The slack it allows is 0.002: the integral's error over 0.307.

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

- The coefficients, and with them every figure of the fit's error (`R386_FIT_OWED`). Until they are
  pasted, the five cases that read them fail and name the marker.
- The test's seconds. By arithmetic the file evaluates the lobe about 14 million times; at 100 to
  200 ns each in a debug build that is 1.5 to 3 seconds.
- Everything about the drawn model: its cost, its registers, its pictures.
