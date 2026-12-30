# How bright a clear sky is overhead: the grounding

Roadmap R525 (2026-12-25). **Read and worked out by arithmetic, nothing of the engine built or run.** The
sky's first page, [the sky](sky-2026-09-30.md#why-noon-is-slate), gives the zenith of its noon sky as
about 1,150 cd/m² against 1,260 for the CIE clear sky, with no source for either. A year of
measurements puts a clear zenith under a high sun several times higher. This page asks whether the
page, the model or the comparison is wrong.

**In one paragraph.** The page's two figures are wrong by about four times, and nothing read here shows
the model dim. The tree's own formulas give that sky a zenith of about **4,950 cd/m²**; how 1,150 came
about is not known. The published relation for the standard clear sky gives **5,150** in the same air
under the same sun, and reaches 1,260 only with the sun some 20° to 25° up. A regression of Tokyo's
measurements gives **5,290** for its own clear sky, and 3,300 to 4,300 for a sky as clear as the
tree's. Where the model is furthest off it is **bright, and with the sun close to overhead**: 1.23 of
the standard sky with the sun 70° up at a turbidity of 2, 1.39 at 2.5. No code, constant or test holds
either figure, and no change to the model is made here.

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
of it even in this clear air. The page calls its 1,150 single-scattered; single scattering is 3,767.
**Why it was 1,150 is an inference, and two fit equally**: the molecules' part alone is 1,191, the
aerosol left out, and the whole of the single scattering divided once too often by π is 1,199. Neither
the page nor the change that wrote it shows its working, so neither is claimed.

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
  the clean air's. **The two turbidities are not one scale**, so the engine's is carried over by its
  beam: T_v = −ln(beam / light outside the air) (9.9 + 0.043 m) / m, m the air mass, which is their
  formula, over the engine's own 128 klux. A turbidity of 1.6 has T_v = 1.89 and 2 has 2.30. A tenth
  of T_v moves the zenith at 66° by 190 cd/m². Over the paper's own 133.8 klux T_v would be 2.30 and
  that zenith 5,930; with the engine's 1.6 written straight in it would be 4,600, and with its Linke
  turbidity (2.76, by R182's page) 6,800. So the mapping is worth 11 % down to 32 % up, and no choice
  of it comes near 1,260.
- *Tokyo* (Igawa and others 1999): ln L is a fifth-order polynomial in N, its coefficients functions
  of h; from zeniths measured every minute from March 1992 to September 1993. N is the global light
  over that of the standard clear sky at a luminous transmittance of 0.75, so about 1 for a clear sky,
  and that is a hazier air than the tree's (T_v 2.9). **It is steep there**: at 66° N of 0.95, 1 and
  1.05 give 7,080, 5,290 and 3,940.
- *Maryland* (Treado and others 1986): L / D fitted through zero to a year of hourly means, 0.118,
  0.190 and 0.400 with the sun 20° to 30°, 30° to 50° and over 50° up. "Clear" there is judged by the
  sun's beam alone, and the authors put the high readings down to cloud overhead.
- *Preetham, Shirley and Smits 1999*, a fit to simulated skies whose turbidity is defined as the
  engine's is, the whole air's optical depth over the clean air's. Fitted from 2 to 6; the review
  finds it wrong below 2.

The zenith in cd/m²:

| Turbidity, sun | The tree's sky | Standard clear sky, the same air | Tokyo, its clear sky (N = 1) | Tokyo, at the tree's own N | 1999 fit | Maryland's ratio × the tree's level light |
|---|---|---|---|---|---|---|
| 1.6, 66° (the page's noon) | **4,950** | 5,150 | 5,290 | 3,270 to 4,270 | out of its range | 6,370 |
| 2, 30° | 1,760 | 1,760 | 1,650 | 1,100 to 1,320 | 3,490 | 1,630 to 2,620 |
| 2, 50° | 3,110 | 3,450 | 2,910 | 1,920 to 2,460 | 4,880 | 3,290 to 6,920 |
| 2, 70° | 8,490 | 6,890 | 6,330 | 4,320 to 5,660 | 7,370 | 7,650 |

Two columns are weaker than the others. **The tree's own N** is its global light on the level by the
paper's formula: 1.065 to 1.10 over 128 klux outside the air, 1.02 to 1.05 over 133.8, the two ends of
each range. The paper holds the coefficients of its sky's shape at their values for N = 1 beyond it
and says nothing of its zenith there, so past 1 the relation is at the edge of what it was fitted to.
**Maryland's** ratios have cloud overhead in them, which the authors say raises them, so its figures
are more than a cloudless zenith's; they are also one ratio for every sun over 50°, and 30° and 50°
stand on the edges of two bands.

The zenith over the level sky light, L / D:

| Sun | The tree's sky | Standard clear sky |
|---|---|---|
| 30° | 0.128 | 0.156 |
| 50° | 0.180 | 0.234 |
| 66° | 0.311 | 0.384 |
| 70° | 0.444 | 0.446 |

- **Against the standard clear sky in the same air** the model's zenith is 0.96, 1.00, 0.90 and 1.23,
  in the table's order.
- **Against Tokyo's it is even or bright.** It is 0.94, 1.07, 1.07 and 1.34 of the regression's own
  clear sky, which is a hazier air; at the tree's own N it is 1.2 to 1.5, 1.3 to 1.6, 1.3 to 1.6 and
  1.5 to 2.0.
- **It is furthest off with the sun close to the zenith, and more so in haze.** With the sun 70° up it
  is 1.04 of the standard sky at a turbidity of 1.6, 1.23 at 2 and 1.39 at 2.5 (11,250 against 8,080),
  which most test scenes write; with the sun 66° up at 2.5 it is 1.21. At 30° and 50° it is 0.90 to
  1.07 at any of the three. That excess is a finding about the model that this page does not settle.
- Its zenith over its level light is 18 to 23 % under the standard's from 30° to 66°, its level light
  being 17 to 24 % over the standard's; that light is within 15 % of Bird and Hulstrom's at the same
  aerosol, by the table on R182's page.
- The sources spread as widely: in the air Tokyo's N of 1 stands for, the standard's relation gives
  6,990 at 66° against Tokyo's 5,290, and the 1999 fit is twice either with the sun at 30°. So no
  fault of the model is shown, and its zenith is not shown right to better than those spreads.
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

The page's conclusion holds with other numbers: the sky is not dim and the sand is bright. Noon is
slate because the zenith is a seventh of the metered white, not because the sky is dim.
**Nothing in the model, a shader, a constant or a test is changed by this row.**

**What a test holds** (R529, 2026-12-25; run on MSVC, GCC and Clang by 2026-12-27, and it passes).
`domain/gfx/tests/sky_zenith_tests.cpp` takes the mirror's zenith, marched and by its sky-view table,
with the sun 30°, 50°, 66° and 70° up at turbidities of 1.6 and 2 and a regional albedo of 0.3, and
holds it three ways. Each bound is an inequality, a quotient of published figures or the marches' own
step errors, takes nothing from what the tree's sky gives (whose zeniths were on this page already),
and is not rounded:

- *Never under a floor that needs no source*: what the air scatters once, dimmed by its whole depth
  along the sun's slant and again overhead.
- *Within 1.345 of the standard clear sky either way*, at the turbidity the air's own beam gives. That
  is how far apart that source's own two statements of its clear zenith are with the sun 66° up (6,310
  and 4,690, below). **The source gives the spread at 66°; using it at 30°, 50° and 70° is this test's
  choice and not the source's.** By the relations above the same two statements are 1.80, 1.53 and 1.31
  apart at those three, so at 70° the test allows a little more than they do; the tree's 1.23 there is
  inside both.
- *The table's zenith within 2 % of the march's*: the ring its top row is, and its 32 steps against 48.

By the tree's formulas, its tables' own bilinear reads included, worked by a script and not by the
test:

| Turbidity, sun | Zenith, cd/m² | The floor | Over the standard sky |
|---|---|---|---|
| 1.6, 30° | 1,540 | 670 | 1.02 |
| 1.6, 50° | 2,550 | 1,330 | 0.86 |
| 1.6, 66° | 4,770 | 3,080 | 0.93 |
| 1.6, 70° | 6,030 | 4,110 | 1.01 |
| 2, 30° | 1,740 | 670 | 0.99 |
| 2, 50° | 3,090 | 1,540 | 0.90 |
| 2, 66° | 6,470 | 4,110 | 1.09 |
| 2, 70° | 8,460 | 5,670 | 1.23 |

The table's zenith is within 0.3 % of the march's in all eight, so all three were expected to pass, and do.

**It also holds the marched zenith to its own figure at each of the eight points**, so that a change of
the model shows even inside the published bound: 1,536, 2,547, 4,768 and 6,032 cd/m² at a turbidity of
1.6 and 1,738, 3,091, 6,471 and 8,460 at 2, each within 0.2 %. These are the tree's own and no source's,
summed by two scripts written apart. As first run the two stood up to 0.04 % apart, which was a rounding
slip in one; mended, they agree to a ten-thousandth of a cd/m², and the tolerance is five times that
first difference. The test's runs confirm them, and a difference outside the tolerance is a finding to
report, not a figure to move quietly. The table's zenith is up to 0.22 % under the march's, past that
tolerance, so the march alone is pinned.

Two more things the arithmetic shows. At a turbidity of 2.5, which the test leaves out, the zenith with
the sun 70° up is 1.40 of the standard's (1.39 by the direct sum above) and would be outside the second
bound. And the old 1,150 would fail the first two, at 0.37 of the floor and 0.22 of the standard.

**What it does not hold**: the zenith over the level light, which was worked out and is under its bound
at one sun (below); anything the GPU wrote (below), a haze past a turbidity of 2, a sun over 70°
or under 30°, and the table's read at the exact zenith. The table's top row is a ring 1.7° round the
zenith, and a lookup inside it returns the ring at the pixel's own azimuth (straight up, at azimuth 0):
12 % over the zenith's own luminance towards a sun 70° up at a turbidity of 2, 11 % under it on the
other side. The test takes the ring's mean, which is the zenith's within 0.3 %.

## What is not known

- What the 1,260 was read from, and which step made 1,150.
- What the GPU's tables give at the zenith. Every figure of the tree's here is its formulas summed
  directly; the tables are held to the same mirror by `sky_tests.cpp`, for four other skies. A case
  with a device that reads them at the zenith, in cd/m², is not written.
- Whether the table's read inside its first ring can be seen (R532). By arithmetic it is up to 12 % over
  and 11 % under at the zenith itself ("What it does not hold", above), and the shader clamps its lookup
  the same way. Nothing has been drawn: a capture straight up beside the marched reference comes first.
- **Why the zenith is low for its level light with the sun 50° up** (R529, worked out by a script).
  The tree's L / D over the standard's, with the sun 30°, 50°, 66° and 70° up, is 0.87, **0.78**, 0.82
  and 0.88 at a turbidity of 1.6, and 0.81, **0.76**, 0.89 and 0.99 at 2. The bound argued for it was a
  factor of 1.255 either way, so 0.797 at the least, and 50° is under it at both turbidities. The
  1.345 above is no reason for this one, since that source's two statements share one L / D; the bound
  is the widest of Maryland's ratios against the relation at the middle of each band of sun: 0.118
  against 0.148 at 25°, 0.190 against 0.184 at 40°, 0.400 against 0.335 at 62° (that site's sun reaches
  74°). Two readings of it, neither settled:
  - *The level light.* The tree's is 17 to 24 % over the standard's in the four skies compared above.
    At 50° with this albedo it is 9 % over at 1.6 and 18 % at 2, and the zenith is 14 % and 10 % under:
    the light is the larger part in the hazier air and the zenith in the clearer.
  - *The band.* Read at its edge, 0.118 against 0.156 at 30°, Maryland would allow 1.32 and all eight
    would pass, the closest by under 1 %. A band's mean is not its edge's value, and that reading has
    nothing for it but that it passes, so it was not taken.

  No test holds this ratio yet. The comparison is left whole to a later row, beside the excess under a
  high sun (R530), and the bound was not widened to keep it here.
- Whether the excess with the sun 20° from the zenith is the aerosol's lobe (its asymmetry, 0.76, and
  its one term) or the sources' smoothing. The standard's relation is a fit, and Maryland's meter
  takes in 15° of sky. A second reading should look for zeniths measured beside a measured aerosol.
  Read for this gap and the one before it (R530): [where a computed clear sky parts from published
  ones](clear-sky-aerosol-lobe-grounding.md).
- The type 12 relation read against its own paper's typical level light (0.10 of the light outside
  the air) gives 4,690 cd/m² at 66° where the turbidity form at its typical 2.5 gives 6,310: the
  source's own spread is a third.
