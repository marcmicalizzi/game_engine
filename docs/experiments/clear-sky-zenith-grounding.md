# How bright a clear sky is overhead: the grounding

Roadmap R525 (2026-12-25). **Read and worked out by arithmetic, nothing of the engine built or run.** The
sky's first page, [the sky](sky-2026-09-30.md#why-noon-is-slate), gives the zenith of its noon sky as
about 1,150 cd/m² against 1,260 for the CIE clear sky, with no source for either. A year of
measurements puts a clear zenith under a high sun several times higher. This page asks whether the
page, the model or the comparison is wrong.

**In one paragraph.** The page is wrong and the model is not. The tree's own formulas give that sky a
zenith of about **4,950 cd/m²**; 1,150 is close to what its molecules alone scatter once (1,191), with
the aerosol and every higher order of scattering left out. The published relation for the standard
clear sky gives **5,150** in the same air under the same sun, and a regression of Tokyo's measurements
**5,290**. The published clear sky reaches 1,260 only with the sun some 20° to 25° up. Over four suns
the model's zenith is 0.90 to 1.34 of those two relations. No code, constant or test holds either
figure.

## The question

1. Where do 1,150 and 1,260 stand, and does anything but prose rest on them?
2. What does the tree's sky give at the zenith, and does that agree with its light on the ground?
3. What do published relations and measurements give under the same conditions?

## Where the figures stand

- `docs/experiments/sky-2026-09-30.md`, "Why noon is slate", and the same pair in
  [renderer](../subsystems/renderer.md#the-sky). Both came with the sky itself (2026-09-30); neither
  shows its arithmetic or names a source.
- Nothing else: a search of the code, shaders, schemas, scenes and tests for the two figures, for
  "zenith" and for a luminance in cd/m² finds no constant and no expectation of a day's sky
  luminance. The exposure is metered from the sky's own sums (`sky_frame_main`), not from a figure.
- `domain/gfx/tests/sky_balance_tests.cpp` holds the sky's light on level ground, and the sun's,
  within stated factors of published models. It holds no luminance in any direction, which is how the
  figure stood unchecked.

## The sources

| Source | Read at | How read | Terms as read | Used for |
|---|---|---|---|---|
| Darula and Kittler 2002, *CIE General Sky Standard Defining Luminance Distributions*, eSim | publications.ibpsa.org, the association's own proceedings | saved PDF, whole, as text | none stated | the standard clear skies' zenith by sun and turbidity, and over the level light |
| Igawa, Nakamura and Matsuura 1999, *Sky Luminance Distribution Model for Simulation of Daylit Environment*, Building Simulation | the same | saved PDF, whole, as text | none stated | a regression of measured zeniths |
| Treado, Remmert and Bean 1986, NBSIR 85-3251 | nvlpubs.nist.gov, the agency's own publications | saved PDF, its recognised text, sections 2, 3.1.1 and 4 | an agency's report; no terms found in the text | measured zenith over level sky light |
| Zotti, Wilkie and Purgathofer 2007, *A Critical Review of the Preetham Skylight Model*, WSCG | www.cg.tuwien.ac.at, the authors' institute | saved PDF, whole, as text; its plots not read | personal and classroom copies free, others by permission | Preetham, Shirley and Smits's 1999 zenith formula and where it fails |

**Not read, and pinning nothing**: the standard itself (ISO 15469:2004, CIE S 011); Preetham, Shirley
and Smits 1999 (its authors' address answers 404; its formula is taken from the review above); Karayel
and others 1983, a relation from San Francisco's measurements; Gillette 1983 (NBS Building Science
Series 152), whose equation for the clear zenith has lost an exponent in the recognised text. Two
sources say the standard fixes only relative luminances: "the CIE clear sky's 1,260" is no figure of
the standard's without a sun, an air and a relation to go with it.

## What the tree's own sky gives

By the formulas of `domain/gfx/tests/sky_reference.h` and the air of `domain/sky/src/earth.cpp`,
worked in double as a direct sum along each ray, with no table between. Luminance is Rec. 709's
weights over the three channels at 128,000 lux a sun unit.

**The check on the working**: at turbidity 2 it gives a beam of 80.9, 94.7 and 100.0 klux and a level
sky light of 13.8, 17.3 and 19.1 with the sun 30°, 50° and 70° up, where the mirror's own table has
80.9, 94.7, 100.1 and 13.7, 17.3, 19.1 ([the sun against the
sky](sun-and-sky-on-level-ground.md#the-engines-sky-against-them)). At the page's noon it gives a
metered 113.1 klux, and the page's capture reads 113.

**The page's noon** (turbidity 1.6, the sun 66° up, a regional albedo of 0.38), the zenith in cd/m²:

| Part | cd/m² |
|---|---|
| light the molecules scatter once | 1,191 |
| light the aerosol scatters once | 2,576 |
| every higher order | 1,187 |
| **the sky drawn** | **4,954** |

The zenith is 24° from that sun, inside the aerosol's forward lobe, so the aerosol is the largest part
of it even in this clear air. The page calls its 1,150 single-scattered; single
scattering is 3,767, and 1,150 is within 4 % of the molecules' part alone. That the aerosol was left
out is an inference from the size: the page shows no working.

**Against its own light on the ground.** That sky puts 15.9 klux on level ground. A uniform sky of
luminance L puts π L there, so its mean by that measure is 5,070 cd/m² and the zenith is 0.98 of it.
A zenith of 1,150 would be 0.23 of it, where the standard clear sky's is 1.21 under that sun. So 1,150
did disagree with the tree's own sky light, and the sky as drawn does not.

## What published skies give

**The relations**, in this page's notation: h the sun's height, L the zenith's luminance in kcd/m²,
D the sky's light on level ground in klux.

- *The standard clear skies* (Darula and Kittler 2002):
  L = (a₁ T_v + a₂) sin h + 0.7 (T_v + 1) q + 0.04 T_v and L / D = (b q + e sin h) / (133.8 sin h),
  with q = sin^c h / cos^d h. For the sky of low turbidity (type 12) a₁, a₂, b, c, d, e are 1.036,
  0.710, 23.00, 4.43, 0.74, 18.52. T_v, the luminous turbidity, is the beam's extinction in light over
  the clean air's. The engine's air for a turbidity of 1.6 has T_v = 1.89 and for 2 has 2.30, by their
  formula from the beams above.
- *Tokyo* (Igawa and others 1999): ln L is a fifth-order polynomial in the normalised global light,
  1 for a clear sky, its coefficients functions of h; from zeniths measured every minute from March
  1992 to September 1993.
- *Maryland* (Treado and others 1986): L / D fitted through zero to a year of hourly means, 0.118,
  0.190 and 0.400 with the sun 20° to 30°, 30° to 50° and over 50° up. "Clear" there is judged by the
  sun's beam alone, and the authors put the high readings down to cloud overhead.
- *Preetham, Shirley and Smits 1999*, a fit to simulated skies whose turbidity is defined as the
  engine's is, the whole air's optical depth over the clean air's. Fitted from 2 to 6; the review
  finds it wrong below 2.

The zenith in cd/m²:

| Turbidity, sun | The tree's sky | Standard clear sky, the same air | Tokyo, clear | 1999 fit | Maryland's ratio × the tree's level light |
|---|---|---|---|---|---|
| 1.6, 66° (the page's noon) | **4,950** | 5,150 | 5,290 | out of its range | 6,370 |
| 2, 30° | 1,760 | 1,760 | 1,650 | 3,490 | 1,630 to 2,620 |
| 2, 50° | 3,110 | 3,450 | 2,910 | 4,880 | 3,280 |
| 2, 70° | 8,490 | 6,890 | 6,330 | 7,370 | 7,650 |

The zenith over the level sky light, L / D:

| Sun | The tree's sky | Standard clear sky |
|---|---|---|
| 30° | 0.128 | 0.156 |
| 50° | 0.180 | 0.234 |
| 66° | 0.311 | 0.384 |
| 70° | 0.444 | 0.446 |

- **The model stands beside the measurements.** Its zenith is 0.96, 1.00, 0.90 and 1.23 of the
  standard clear sky's in the same air, and 0.94, 1.07, 1.07 and 1.34 of Tokyo's.
- **What is left is the shape near a high sun.** With the sun 20° from the zenith the model is a
  quarter to a third over, and at 50° a tenth under the standard. Its zenith over its level light is
  18 to 23 % under the standard's from 30° to 66°, its level light being 17 to 24 % over the
  standard's; that light is within 15 % of Bird and Hulstrom's at the same aerosol, by the table on
  R182's page. The standard's relation and Tokyo's differ by 3 to 19 %, and the 1999 fit is twice
  either with the sun at 30°, so none of this is a fault shown.
- **1,260 is a low sun's.** Type 12 gives it with the sun 25° up in the page's air and 20° up at a
  T_v of 2.5. At 66° a zenith of 1,260 would go with 3.3 klux of sky light, a fifth of the tree's.
- **The sixfold gap was the figure's and not the sky's.** 0.400 times 19.1 klux is 7,650 cd/m², six
  times 1,260; the tree's own zenith under that sun is 8,490.

## What follows

| What | Value | Source |
|---|---|---|
| The zenith of the page's noon sky as drawn | about 4,950 cd/m² | the tree's formulas, above |
| The standard clear sky's, the same air and sun | about 5,150 cd/m² | Darula and Kittler 2002 |
| Sunlit sand at that noon (luminance 0.71 of white, 110.9 klux) | 24,900 cd/m² | the tree's formulas |
| The zenith over the sand | 0.20, not a tenth | the two above |

The page's conclusion holds with other numbers: the sky's brightness is right and the sand is bright.
Noon is slate because the zenith is a seventh of the metered white, not because the sky is dim.
**Nothing in the model, a shader, a constant or a test is changed by this row.**

## What is not known

- What the 1,260 was read from, and whether 1,150 left the aerosol out by intent.
- What the GPU's tables give at the zenith. Every figure of the tree's here is its formulas summed
  directly; the tables are held to the same mirror by `sky_tests.cpp`.
- Whether the excess with the sun 20° from the zenith is the aerosol's lobe (its asymmetry, 0.76, and
  its one term) or the sources' smoothing. The standard's relation is a fit, and Maryland's meter
  takes in 15° of sky. A second reading should look for zeniths measured beside a measured aerosol.
- The type 12 relation read against its own paper's typical level light (0.10 of the light outside
  the air) gives 4,690 cd/m² at 66° where the turbidity form at its typical 2.5 gives 6,310: the
  source's own spread is a third.
