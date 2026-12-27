# Energy in the BSDF: the white furnace of `brdf.slang` and the published remedies

Roadmap R238 (2026-12-11, batch 92). **Read and integrated on the CPU, nothing built, run on a
device or measured**: this page has what was read and how far, the directional albedo of today's
model and of each published remedy by angle and roughness (a white furnace, integrated
numerically), what each remedy would add to a pixel of the resolve, and a recommendation. The
model does not change here; the change is roadmap R386. The model as it is lives in
[gfx](../subsystems/gfx.md) ("The BSDF" and "A dielectric's own reflectance") and in
`domain/gfx/shaders/brdf.slang`, mirrored in double precision by `domain/gfx/tests/brdf_reference.h`.

## The question

R234's independent read (2026-11-26) found that the whole BSDF with a white base returns more
light than it receives toward grazing: 1.71 at roughness 0.1 and n·v 0.01. The row asks where and
by how much the model gains and loses, what the published remedies are, what each costs a pixel,
and which to build. **The resolve's cost is the constraint**: the forest's resolve holds 168
registers a thread and twelve of an SM's 48 warps
([occupancy reference loads](occupancy-reference-loads.md),
[frame waits](frame-waits-on-the-card.md#why-the-resolve-holds-a-fifth-of-the-slots)), so it waits
on dependent reads and a value held live across the light loop is a register every pixel pays; a
remedy that adds a texture read per pixel starts behind one that adds arithmetic.

## What was read

"Read" means the page passed whole through the fetch tool and its account was read; a PDF was not
opened (none was downloaded), so a source known only through another's account is **secondary**.
No number on this page is taken from any source's code: every number below was computed here.

| Source | How far | Licence | What was taken |
|---|---|---|---|
| Khronos, *glTF 2.0 Specification*, Appendix B "BRDF Implementation" (the AsciiDoc source in the Khronos glTF repository) | read: `fresnel_mix`, "Masking-Shadowing Term and Multiple Scattering", "Coupling Diffuse and Specular Reflection" | Khronos specification copyright: use and reproduction of the unmodified text permitted | That `fresnel_mix` mixes the diffuse base and the specular layer by Schlick's Fresnel at \|V·H\|, which is the coupling `brdf_eval` draws; that the specification calls it "simple and cheap" but "not very accurate" and says it breaks energy conservation; Burley's (1 − F(n·l))(1 − F(n·v)) as conserving but dark at grazing; Jakob's layered framework as too heavy for textured materials; Kulla and Conty's tabulated Fresnel-weighted albedo (16³ said to suffice); the multiple-scattering pointers (Heitz 2016, Kulla and Conty 2017, Turquin 2019) |
| Google, *Filament* (the design document, `Filament.md.html`) | read: the specular energy-loss section, the IBL pre-integration and the multiscattering IBL form | the project is Apache-2.0; only the document's formulas were taken | Turquin's form as Filament writes it, f = f_ss (1 + F0 (1/r − 1)) with r the lobe's albedo at F0 = 1, read from the DFG table's second channel; the DFG table indexed by n·v and roughness, sampled bilinearly, RG16F because 8 bits lack precision; that the analytic approximations (Karis 2014 after Lazarov 2013, Narkowicz 2014) "are not compatible with the energy compensation term"; that Filament's own Lambert lobe takes no Fresnel off |
| Academy Software Foundation, *OpenPBR Surface* specification | read to about half (the layering and the specular sections) | not read; only the structure of the formulas taken | The albedo-scaling approximation, a lobe plus (1 − E(ω_o)) times what lies under it, energy-conserving and passing a white furnace but "non-reciprocal"; a reciprocal alternative in (1 − E(ω_i))(1 − E(ω_o)) with a normalization; that single-scattering microfacet lobes do not conserve energy and an implementation "should ideally" compensate, by Heitz 2016a, Kulla 2017 or Turquin 2019 (the last "at the expense of reciprocity"); albedos tabulated or computed |
| B. Opsenica, "Image Based Lighting with Multiple Scattering" (bruop.github.io), after **C. J. Fdez-Agüera, "A Multiple-Scattering Microfacet Model for Real-Time Image Based Lighting", JCGT 8(1), 2019** | the blog read; the paper **secondary** (its JCGT page returned no text) | the blog states only a copyright; formulas only | E_ss = F0 A + B, E_ms = 1 − (A + B), F_avg = F0 + (1 − F0)/21, F_ms E_ms = E_ms E_ss F_avg / (1 − F_avg E_ms), the diffuse weight 1 − E_ss − F_ms E_ms, all from the split sum's two numbers with no further table |
| M. Pharr, W. Jakob, G. Humphreys, *Physically Based Rendering* 3rd ed., §8.5 "FresnelBlend" | read | CC BY-NC-ND 4.0 (the text); the formula is Ashikhmin and Shirley's | Ashikhmin and Shirley 2000's coupled diffuse, (28 R_d / 23π)(1 − R_s)(1 − (1 − n·ω_i/2)⁵)(1 − (1 − n·ω_o/2)⁵), stated to be reciprocal and to conserve energy with its own specular lobe |
| E. Heitz, J. Hanika, E. d'Eon, C. Dachsbacher, "Multiple-Scattering Microfacet BSDFs with the Smith Model", SIGGRAPH 2016 | the project page read | none stated | A random walk on the Smith microsurface, stochastic evaluation, energy-conserving and reciprocal; not suitable for one sample a pixel in real time |
| C. Kulla, A. Conty, "Revisiting Physically Based Shading at Imageworks", SIGGRAPH 2017 course | **secondary** (through glTF's and Filament's accounts; the slides are a PDF) | — | The compensation lobe (1 − E(μ_o))(1 − E(μ_i)) / (π (1 − E_avg)), scaled for Fresnel by F_avg² E_avg / (1 − F_avg (1 − E_avg)) (the form written here from those accounts and checked by its white-furnace identity below) |
| E. Turquin, "Practical multiple scattering compensation for microfacet models", 2019 | **secondary** (Filament, OpenPBR) | — | The scaling form above |
| C. Kelemen, L. Szirmay-Kalos, "A microfacet based coupled specular-matte BRDF model with importance sampling", Eurographics 2001 | **not read**; known only as OpenPBR's reciprocal alternative | — | nothing beyond that form |
| B. Karis, "Physically Based Shading on Mobile", 2014 (the source of `brdf_env_fit`) | **could not be opened**: the page refused the fetch (403) and was not asked again; on 2026-12-24 the author's own blog held no copy and a search found no other host that publishes it in its own right | — | nothing new; the fit's ten coefficients and its exponent, as the tree has them, have been checked against no opened source. The fit is measured below against this model |

## How the numbers were made

A scratch integrator (Python, standard library, one core, outside the repository and not
committed; kept in the local folder with R238's other scratch) evaluates `brdf_reference.h`'s
stand-in branch (no declared reflectance: F0 0.04 for a dielectric, the base colour for a metal,
F90 1) term for term — `alpha_of`, `d_ggx`, `v_smith`, `f_schlick`, the n·v clamp at 10⁻⁴ — and
integrates the directional albedo E(μ_o) = ∫ f μ_i dω_i:

- **The specular lobe** in half-vector space, with dω_l = 4 (v·h) dω_h, on a 256 × 128 midpoint
  grid in the variable whose density is D(h) cos θ_h, so even the narrowest lobe (roughness 0.045,
  α 0.002) is resolved.
- **The diffuse lobe** on a 128 × 128 cosine-weighted grid. Today's diffuse factor 1 − F(v·h)
  depends on the view and the light and not on roughness, so its albedo is a function of n·v alone.

**Checks.** The integrator reproduces the tree's own measured furnace (gfx.md, from
`sampling_tests.cpp`'s quadrature): white metal at n·v 0.95 and roughness 0.30, 0.50, 0.75, 1.00 —
0.9903, 0.9118, 0.6268, 0.3168 here against 0.9901, 0.9118, 0.6269, 0.3168 there; white dielectric
at roughness 1 — 0.9726 against 0.9726; and R234's 1.71 at roughness 0.1, n·v 0.01 (1.706 here).
Four times the samples moves E by 0.003 at the hardest cell (roughness 0.1, n·v 0.01) and by less
than 10⁻⁴ elsewhere. "Roughness" throughout is the perceptual roughness the material holds, α its
square.

**Corrected 2026-12-22** ([brdf energy fit](brdf-energy-fit.md#two-corrections-to-the-earlier-pages-numbers)):
at roughness 1 a closed form gives 0.9538 at n·v 0.01 and 0.8478 at 0.05 for a white metal, not the
0.949 and 0.851 below, and the average at roughness 0.1 is nearer 0.9994 than 0.998. The integrator
also divided D out before evaluating it, so it did not see the floor `d_ggx` puts under its
denominator, which cuts the drawn lobe below roughness 0.065.

## Today's model

### The whole BSDF, white dielectric (E_spec(0.04) + E_diffuse)

| roughness \ n·v | 1 | 0.95 | 0.75 | 0.5 | 0.25 | 0.1 | 0.05 | 0.01 |
|---|---|---|---|---|---|---|---|---|
| 0.045 | 1.000 | 1.000 | 1.000 | 1.025 | 1.215 | 1.546 | 1.717 | **1.856** |
| 0.1 | 1.000 | 1.000 | 1.000 | 1.025 | 1.214 | 1.535 | 1.680 | 1.706 |
| 0.25 | 1.000 | 1.000 | 1.000 | 1.026 | 1.181 | 1.351 | 1.399 | 1.447 |
| 0.5 | 0.997 | 0.996 | 0.997 | 1.011 | 1.059 | 1.110 | 1.132 | 1.151 |
| 0.75 | 0.985 | 0.985 | 0.986 | 0.990 | 1.004 | 1.024 | 1.035 | 1.048 |
| 1 | 0.972 | 0.973 | 0.974 | 0.976 | 0.982 | 0.993 | 1.001 | 1.013 |

The diffuse lobe alone keeps 0.960 face on and 0.934 at n·v 0.01, whatever the roughness: for
most light directions the half vector is far from the view, v·h is large and Schlick's F there is
near 0.04, so the diffuse gives up almost nothing however much the specular reflects. The specular
lobe alone climbs from 0.04 to 0.922 at grazing on a smooth surface. **The gain is the sum of the
two**: up to **+86 %** (1.856 at the roughness floor, n·v 0.01), +71 % at roughness 0.1, and some
gain wherever n·v is under about 0.5 at roughness 0.5 or less. This is the coupling glTF's own
sample implementation draws and its specification calls non-conserving; the declared
reflectances of R234 inherit it (gfx.md quotes 1.73 for the 1.33 index).

### The specular lobe alone, white metal (F0 = 1): what single scattering loses

| roughness \ n·v | 1 | 0.95 | 0.75 | 0.5 | 0.25 | 0.1 | 0.05 | 0.01 |
|---|---|---|---|---|---|---|---|---|
| 0.045 | 1.000 | 1.000 | 1.000 | 1.000 | 1.000 | 1.000 | 0.999 | 0.973 |
| 0.1 | 1.000 | 1.000 | 1.000 | 1.000 | 0.999 | 0.993 | 0.974 | 0.882 |
| 0.25 | 0.996 | 0.995 | 0.994 | 0.989 | 0.961 | 0.892 | 0.885 | 0.948 |
| 0.5 | 0.916 | 0.912 | 0.892 | 0.857 | 0.842 | 0.894 | 0.930 | 0.966 |
| 0.75 | 0.627 | 0.627 | 0.633 | 0.663 | 0.744 | 0.851 | 0.909 | 0.962 |
| 1 | **0.307** | 0.317 | 0.365 | 0.451 | 0.598 | 0.760 | 0.851 | 0.949 |

**The loss is worst face on at roughness 1: 69 % of the light is lost** (0.307), 37 % at roughness
0.75, 8 % at 0.5. Face on, half of the visible microfacets of a fully rough surface turn the light
below the horizon, which single scattering drops; at grazing the visible facets lean toward the eye
and send it up, so the albedo rises again (0.949 at n·v 0.01). Averaged over the hemisphere
(E_avg = 2∫E μ dμ) a white metal keeps 0.998, 0.987, 0.883, 0.656 and 0.409 at roughness 0.1,
0.25, 0.5, 0.75 and 1. A white dielectric at roughness 1 loses 2.8 % face on, the specular lobe's
loss under a diffuse lobe that does not take it back.

### The hemisphere term the resolve draws

The resolve's ambient is not the BSDF integrated: it is `albedo (1 − m) + F0 a + b`, with (a, b)
from `brdf_env_fit`, Karis's analytic fit (the stand-in's branch; R234's declared branch gives up
only what exceeds the stand-in's 4 %). For a white dielectric that is **1 + (0.04 a + b), above 1
at every angle and roughness**: 1.016 at roughness 1, 1.044 face on at the floor, and 1.91 at
grazing on a smooth surface. For a white metal it is a + b, which the next section shows is not
this model's albedo.

### Karis's fit is not this model's split sum

The split sum's two numbers satisfy A + B = E1, the white metal's albedo above, and 0.04 A + B =
the dielectric's specular albedo. Against the integrals of this model's lobe (GGX, Smith
height-correlated, Schlick), the fit `brdf_env_fit` carries gives a + b from **0.47 to 1.47 times
E1**: at roughness 1 it is 0.450 at every n·v, where the model's albedo runs from 0.307 face on to
0.949 at grazing (a 46 % overestimate face on, a 53 % underestimate at grazing). It was fitted to
another engine's table on mobile, and Filament says such fits are not compatible with energy
compensation; both remedies below that read E would inherit its error, which is why the fit is
replaced rather than reused (a white metal "compensated" through it reaches 2.11 at roughness 1,
n·v 0.01).

## The remedies, by furnace

Each table is the directional albedo of a white surface integrated exactly as above, with the
remedy's E either integrated (the remedy's own best) or read from the form named.

### The diffuse lobe's coupling (white dielectric, whole BSDF)

| Remedy | Source | Range over the grid | Notes |
|---|---|---|---|
| D0, today: ρ (1 − F(v·h)) / π | glTF `fresnel_mix` | 0.972 to **1.856** | gains below n·v 0.5 |
| D1, albedo scaling: ρ (1 − E_spec(μ_o)) / π | OpenPBR | **1.000** everywhere with E integrated | non-reciprocal; one value a pixel |
| D2, reciprocal: ρ (1 − E(μ_o))(1 − E(μ_i)) / (π (1 − E_avg)) | OpenPBR's alternative, Kelemen 2001 (not read) | 1.000 with E integrated (its albedo at μ_o is 1 − E(μ_o) exactly) | needs E at every light's μ_i |
| D3, Ashikhmin–Shirley's coupled diffuse, R_s 0.04, under today's GGX | Ashikhmin and Shirley 2000 (PBRT) | 0.103 to 0.970 | its factors fit its own lobe, not GGX: loses up to 90 % at grazing; rejected |
| D4, today's 1 − F(v·h) kept and scaled by 1 − E_spec(μ_o) | (a variant) | 0.939 to 0.995 | Fresnel taken twice: 4 to 6 % dark everywhere |

### The specular lobe's lost energy (white metal)

| Remedy | Source | White metal | Grey metal, F0 0.5, roughness 1, n·v 1 / 0.25 / 0.01 |
|---|---|---|---|
| S0, today: single scattering | — | 0.307 to 1.000 | 0.153 / 0.304 / 0.496 |
| S1, scaling: f_ss (1 + F0 (1/E1(μ_o) − 1)) | Turquin 2019, Filament | 1.000 with E1 integrated | 0.327 / 0.407 / 0.509 |
| S2, a compensation lobe (1 − E1(μ_o))(1 − E1(μ_i)) F_ms / (π (1 − E_avg)) | Kulla and Conty 2017 | 1.000 with E integrated (F_avg = 1 makes the Fresnel factor 1) | 0.266 / 0.370 / 0.504 |
| S3, the random walk | Heitz et al. 2016 | the reference | not real time |

The two practical forms agree on white and differ on colour by up to 0.06 at roughness 1 face on;
below roughness 0.5 they are within 0.01. Neither was compared here with the random walk, so which
is nearer the truth on a coloured metal is not settled by this page.

### The hemisphere term

Fdez-Agüera's form takes everything from the split sum's (A, B): specular E_ss + F_ms E_ms, diffuse
weight 1 − E_ss − F_ms E_ms. For any (A, B) a white dielectric and a white metal come back exactly 1
(the algebra closes), so its accuracy is the accuracy of (A, B) as this model's.

### Where E comes from

The remedies that conserve (D1, S1 and the hemisphere's split) need E1(μ_o, roughness) and the
dielectric's E(μ_o, roughness), that is the split sum's A and B. Their accuracy is the remedy's.
Fitted by least squares to this model's A and B on a 24 × 16 grid, checked between its points:

| Form of (A, B) | Largest error in E1 | Largest error in 0.04 A + B | A pixel pays |
|---|---|---|---|
| Karis 2014 (today's `brdf_env_fit`) | 0.465 (49 %) | 0.080 | about 12 operations, one `exp2` |
| polynomial in √(n·v) and roughness, 5 × 5 terms each | 0.031 (3.5 %) | 0.031 | about 50 multiply-adds |
| the same, 6 × 5 | 0.027 (3.1 %) | 0.032 | about 60 |
| structured: 5 × 5 plus r^i (1, √(n·v)) 2^(−2 n·v / (α + 0.02)), 35 terms each | 0.011 (1.3 %) between the fit's points; **0.031 at worst** on a denser 40 × 30 check | 0.011; 0.024 | about 70 multiply-adds, one `exp2`, one `sqrt` |
| a 32 × 32 table in (√(n·v), roughness), bilinear | **0.004 (0.4 %)** | 0.003 | one filtered fetch (RG16F, 4 KB) and about 8 operations |
| a 32 × 32 table linear in n·v | 0.032 | 0.014 | the same |
| a 16 × 16 table in √(n·v) | 0.036 | 0.051 | the same, 1 KB |

The hard region for every form is grazing on a smooth surface, where E1 falls steeply below n·v
0.05 at roughness 0.1; the square root of n·v as the table's axis is what lets 32 texels hold it.

## What each remedy adds to a pixel

Counts are estimates from the formulas, not from the compiler; the driver's registers and the
milliseconds are the night's to measure (R386). "Per light" is inside the resolve's light loop,
whose lights the grid bounds ([many lamps](many-lamps-grounding.md)).

| Remedy | Per pixel, once | Reads | Per light | Held across the light loop |
|---|---|---|---|---|
| today | the fit, ~12 ops (in the hemisphere, after the lights) | 0 | 1 − F: 3 ops | — |
| D1 + S1 + the split, (A, B) from Karis's fit | ~6 ops more | 0 | ≈ +3 (k = 1 + F0 c, then a multiply; the 1 − F goes) | +1 (c; the diffuse weight folds into `diffuse_keep`) — **and the wrong E** |
| D1 + S1 + the split, the structured fit | ~75 ops (replacing ~12) | 0 | ≈ +3 | +1 |
| D1 + S1 + the split, the 32 × 32 table | ~8 ops | **1 dependent fetch**: after the material record and the roughness texel | ≈ +3 | +1 if fetched before the loop and waited on; or +3 (two accumulators, scaled after the loop) to hide the fetch behind the loop's shadow rays |
| D2 (reciprocal diffuse) or S2 (Kulla–Conty) | as above, plus E_avg (1-D) | as above | **E at μ_i for every light**: ~75 ops or a fetch per light | +2 |
| S3 (random walk) | — | — | a stochastic walk a sample | not for the resolve |

The per-light work does not grow with the recommended form: the diffuse lobe's weight no longer
depends on the light, so the per-light Fresnel subtraction goes and only the specular lobe's
multiplier comes in.

## Recommendation

1. **Replace `brdf_env_fit` by this model's own split sum** (A, B) for its own lobe, one function
   every reader already calls (the resolve, `hit_shade`, `gi_update`, `water_refract`), fitted to
   the integrals the reference computes and **one-sided**: shifted up by its largest
   under-estimate, so that the estimate of E is never below the integral and no remedy built on it
   can return more than 1. The structured 35-term form is the first candidate (no read; the
   resolve's arithmetic hides behind its waits better than a dependent fetch does); the 32 × 32
   table in √(n·v) is the fallback if the night measures the arithmetic dearer than the read or
   the error matters.
2. **Turquin's multiplier on the specular lobe**, k = 1 + F0 (1/E1 − 1), from that E1, once a
   pixel; every light's specular is multiplied by it.
3. **The diffuse lobe by albedo scaling**: ρ (1 − m) / π times 1 − k_d E_d(μ_o), where E_d and
   k_d are the dielectric's (the stand-in's 0.04 A + B and its multiplier, or a declared
   material's largest F0 and its F90, as `brdf_diffuse_fresnel` takes them today), replacing the
   per-light 1 − F(v·h). The weight is one scalar a pixel at every metallic value — the diffuse
   that glTF's mix of a dielectric and a metal BRDF gives — so it folds into `diffuse_keep` and
   holds no register of its own; the specular lobe keeps its single blended F0 as today.
4. **The hemisphere by Fdez-Agüera's split** from the same (A, B), so the ambient and the lights
   agree. **Dropped 2026-12-22**: the two agree only on white, so the hemisphere takes step 2's
   multiplier ([brdf energy fit](brdf-energy-fit.md#one-form-for-every-light)).

With the structured fit made one-sided, the integrated furnace over a 40 × 30 grid is **0.958 to
1.000** for a white dielectric and **0.920 to 1.000** for a white metal (the low end at roughness 1
face on, where the fit is least sure), against today's 0.972 to 1.856 and 0.307 to 1.000; with the
table form both would sit within half a percent of 1. Reciprocity is given up (D1 and S1 are both
non-reciprocal); the reference path tracer is unidirectional, samples and evaluates the same
`eval`, and needs none.

**What it would move.**

- `domain/gfx/shaders/brdf.slang`: `brdf_env_fit` (new coefficients), `brdf_eval` (the diffuse
  weight, the specular multiplier), `brdf_env_specular_of` and `brdf_env_albedo` (the split);
  `brdf_foliage_diffuse_cos`'s normal-incidence 1 − F0 left as it is unless R386 says otherwise.
  Every module that includes it recompiles: the resolve's sixteen modules (about 35 minutes of
  wall in a tree, [pipeline compile grounding](pipeline-compile-grounding.md)), `hit_shade`,
  `gi_update`, `water_refract`, `path_trace`; and the first load of the new binary compiles the
  largest resolve pipeline cold ([resolve cold compile](resolve-cold-compile.md)).
- `domain/gfx/tests/brdf_reference.h`: the same functions in double, with the fit's coefficients.
- The furnace numbers and their bounds: `sampling_tests.cpp`'s white metal (0.28 to 0.36 at
  roughness 1, monotone in roughness, under 1.001) and white dielectric (0.94 to 1), and
  `reference_tests.cpp`'s furnace (0.9746 and 0.3870); gfx.md and renderer.md quote them.
- Every picture a case compares with the reference (shading, attributes, dielectric reflectance,
  transmission, foliage, terrain material, water shading, the lamps, the ground detail, the shore):
  both sides move together, so the cases hold, but every picture moves. Face on, a dielectric's
  ambient drops by about 4 % (its diffuse now gives up the 4 % its specular takes), roughly a code
  or two of 255 on mid-grey; at grazing a smooth dielectric loses up to 46 % of its total; a rough
  metal brightens (×1.06 at roughness 0.5 and about ×3 at roughness 1 face on, in its lights,
  with the structured fit; its ambient about ×2 at roughness 1 against the old fit's 0.45). `dielectric_specular_tests.cpp`'s pin of the folded
  pipeline to the stand-in's bytes holds if both pipelines take the same lines.
- The forest at the owner's settings (a pair, `brdf.slang` is on every pixel's path), the
  resolve's registers by the driver, the frame budgets.

The row is **R386**: *the BSDF conserves energy* — the four steps above, `brdf_reference.h` in the
same commit, a white-furnace case over a dense grid that holds the integrated albedo at or under 1
for a white dielectric and a white metal (and states its lower bound), every pinned picture that
moves attributed in a sentence, the registers and a forest pair.

## What this page does not settle

- Which compensation is nearer the truth on a coloured metal (S1 against S2): needs the random
  walk of Heitz et al. as a reference.
- The cost in milliseconds and registers: estimates only.
- Declared reflectances (R234) were not tabulated; their F0 up to 1 and F90 under 1 follow the same
  formulas.
- Foliage's lobes and the water's own shading are not integrated here.
- Karis 2014, Kelemen 2001, Kulla and Conty 2017, Turquin 2019 and Fdez-Agüera 2019 were not read
  at first hand (above); Karis 2014 was tried again on 2026-12-24 and could not be opened.
