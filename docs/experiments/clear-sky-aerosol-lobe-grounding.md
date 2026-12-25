# Where a computed clear sky parts from published ones: the aerosol's lobe

Roadmap R530 (2026-12-25). **Read, and worked out by a script's hand sum; nothing of the engine built,
run or changed.** [How bright a clear sky is overhead](clear-sky-zenith-grounding.md) left two gaps
between the tree's clear sky and the standard clear sky's published relation. This page asks what
published work says the cause may be, and what would decide it.

**In one paragraph.** The likeliest single cause is the shape of the aerosol's scattering between about
20° and 90° from the sun. The tree's lobe is written with 0.76 but its mean cosine is **0.81**, more
forward than any aerosol mean read here (single types are given up to 0.83), and at 90° it scatters
**0.12** of an even scatterer's light where a measurement gives 0.26 for dust and 0.35 for other air. With
a published lobe that is less forward the zenith under a 50° sun rises towards the standard's, and by its
ratio to the level light too; most of them also lower it under a 70° sun. **No published lobe tried here
closes both gaps at every sun**: those that lift 50° to the standard lift 30° too far. The ground's
reflectance does not explain the second gap, and nothing read shows that the higher orders of scattering
do. **No fault of the model is shown**: the gaps are from a fit to other air, and no
measured zenith with its own aerosol could be set beside the tree's in figures. A later stage would try
one published number, 0.70, behind a switch that is off, judged by pictures.

## The question

1. **Under a high sun the zenith is bright.** With the sun 70° up it is 1.23 of the standard clear
   sky's at a turbidity of 2, more in haze, and 1.34 of the fit to Tokyo's measurements; from 30° to
   66° it is 0.86 to 1.09. The zenith is then 20° from the sun.
2. **With the sun 50° up the zenith is low for the sky's own light on level ground.** Zenith over level
   light is 0.78 (turbidity 1.6) and 0.76 (2) of the standard's ratio, under the bound of 0.797 argued
   from published figures. At 1.6 the level light is 9 % over the standard's and the zenith 14 % under.

## The sources

Every one was read on 2026-12-25. "As text" means a saved PDF's text, its plots not read.

| Source | Read at | How read | Terms as read |
|---|---|---|---|
| Bruneton 2016, *A Qualitative and Quantitative Evaluation of 8 Clear Sky Models*, IEEE TVCG | arxiv.org | whole, as text | © IEEE, personal use; other use by permission |
| Horvath, Alados Arboledas and Olmo Reyes 2018, *Angular scattering of the Sahara dust aerosol*, ACP 18 | acp.copernicus.org | as text; its data supplement not opened | CC BY 4.0 |
| Andrews and others 2006, *Comparison of methods for deriving aerosol asymmetry parameter*, JGR 111 | gml.noaa.gov, the agency's own server | in part, as text | © AGU |
| BenZvi and others 2007, *Measurement of the Aerosol Phase Function at the Pierre Auger Observatory* (Argentina), a preprint | arxiv.org | most, as text | none found in the text |
| de Bary and Eschelbach 1974, *The ratio of primary scattering to total scattering of sky radiance*, Tellus 26 | tellusjournal.org | whole, its recognised text; some columns of its hazier tables are garbled and not used | CC BY 4.0 |
| Jones and others 2013, *An advanced scattered moonlight model for Cerro Paranal*, A&A | arxiv.org | sections 2.4 to 2.6, as text | © ESO |
| Herrero-Anta and others 2023, *Retrieval of aerosol properties from zenith sky radiance measurements*, AMT 16 | amt.copernicus.org | in part, as text | CC BY 4.0 |
| Kocifaj, Kundracik and Barentine 2023, *Aerosol parameters for night sky brightness modelling estimated from daytime sky images*, MNRAS 523 | arxiv.org | in part, as text | © the authors, published by OUP |
| Wagner and others 2015, *A new method for the absolute radiance calibration for UV–vis measurements of scattered sunlight*, AMT 8 | amt.copernicus.org | through a page reader's answers only, its text not seen | CC BY 3.0, by the same answers |
| Darula and Kittler 2002; Igawa and others 1999 | publications.ibpsa.org | whole, as text, again for what they assume | none stated |

**Not read, and pinning nothing**: Dubovik and others 2002 and Hess, Koepke and Schult 1998, the usual
tables of aerosol types (the first's host did not serve it, the second's refused); the manual of the 6S
code (its host's certificate could not be verified). So the types *urban*, *maritime* and *continental
average* have no figure here from their own tables.

## The aerosol's lobe

Notation: χ is the angle from the sun; p(χ) the aerosol's scattering over an even scatterer's, so its
mean over the sphere is 1; g the parameter a formula is written with; ⟨cos χ⟩ the mean cosine, which is
what "asymmetry" means in every measurement below.

**The tree's 0.76 is not an asymmetry of 0.76.** The tree draws Cornette and Shanks' function, which is
Henyey and Greenstein's with a molecule-like factor 1 + cos²χ. That factor sharpens it: worked by
quadrature, ⟨cos χ⟩ is 0.810 for g = 0.76 and 0.757 for g = 0.70.

**What is measured:**

| Air | ⟨cos χ⟩ | Source |
|---|---|---|
| Oklahoma, May, 550 nm, dried | 0.60 ± 0.03 | Andrews 2006 |
| the same, at the air's own humidity | 0.65 ± 0.05, medians 0.59 to 0.72 by method; the sun photometer network's 0.69 to 0.71 | Andrews 2006 |
| Aerosol types at 500 nm, as cited there | dry 0.64 to 0.83, mean 0.72; humid mean 0.79 | Andrews 2006 |
| Sierra Nevada, 532 nm, Saharan dust | 0.71 ± 0.03 | Horvath 2018 |
| Sierra Nevada, no dust, mainly marine | 0.56 ± 0.05 | Horvath 2018 |
| Vienna, urban and continental | under 0.65 | cited in Horvath 2018 |
| Vienna and Brno, October, the network's | about 0.72 | Kocifaj 2023 |

**A measured function is not a one-term one.** Horvath's have p(0°) of 67 (dust) and 31, against 20 and
8 for one Henyey and Greenstein term of the same asymmetry; 0.26 and 0.35 at 90°; 0.31 and 0.59 at 180°,
rising again behind. BenZvi's, fitted from 32° to 147° at 350 nm, needs a second term for the rise
behind: one Henyey and Greenstein term of asymmetry g plus f times a second-order term in cos χ, with
**g 0.6, f 0.4** typical there from June to December and **g 0.7, f 0.5** the default that observatory's
own database had. Bruneton puts
the departure of Cornette and Shanks' function from a typical aerosol's below about 20° from the sun.

p(χ) for every function tried below:

| Function | ⟨cos χ⟩ | 10° | 20° | 24° | 40° | 60° | 90° | 180° |
|---|---|---|---|---|---|---|---|---|
| **The tree's**, Cornette and Shanks, g 0.76 | 0.810 | 21.1 | 8.03 | 5.49 | 1.47 | 0.42 | 0.12 | 0.09 |
| The same, g 0.70 | 0.757 | 16.3 | 7.94 | 5.81 | 1.81 | 0.55 | 0.17 | 0.13 |
| One term, 0.79 | 0.790 | 21.2 | 7.22 | 4.89 | 1.41 | 0.49 | 0.18 | 0.07 |
| One term, 0.76 | 0.760 | 18.4 | 7.32 | 5.14 | 1.59 | 0.57 | 0.21 | 0.08 |
| One term, 0.71 | 0.710 | 14.4 | 7.09 | 5.27 | 1.85 | 0.70 | 0.27 | 0.10 |
| One term, 0.65 | 0.650 | 10.8 | 6.41 | 5.07 | 2.07 | 0.85 | 0.34 | 0.13 |
| One term, 0.60 | 0.600 | 8.5 | 5.71 | 4.73 | 2.19 | 0.97 | 0.40 | 0.16 |
| One term, 0.56 | 0.560 | 7.1 | 5.14 | 4.39 | 2.23 | 1.05 | 0.46 | 0.18 |
| BenZvi's, g 0.7, f 0.5 | 0.700 | 13.9 | 7.12 | 5.37 | 1.94 | 0.71 | 0.21 | 0.24 |
| BenZvi's, g 0.6, f 0.4 | 0.600 | 8.7 | 5.85 | 4.85 | 2.25 | 0.95 | 0.32 | 0.32 |
| Remote continental, spheres, index 1.5 | 0.571 | 6.0 | 4.80 | 4.29 | 2.50 | 1.14 | 0.39 | 0.29 |
| Remote continental, spheres, index 1.3 | 0.655 | 7.8 | 5.08 | 4.38 | 2.17 | 0.87 | 0.27 | 0.39 |

The last two are this page's own sum of Mie's series at 550 nm over the three size modes Jones gives for
the lower air's remote continental aerosol (taken there from Warneck and Williams 2012, not read), with
the paper's two pairs of refractive index and scaling, fitted there to a mountain site; its layer near
25 km is left out. The series evaluated is Mie's for a homogeneous sphere: the electric and magnetic
multipole coefficients, found from the sphere's size parameter and refractive index, summed over their
order into the two scattering amplitudes whose squares give p(χ); it is the method of Jones 2013,
section 2.6, whose code (not opened) is based on Bohren and Huffman 1983 (as cited there, not opened).
**The two rows are this page's own computation, no published table, and an independent second working of
the series gives them again to their last figure.** That working also gives this sum's own scattering
efficiency of 3.105 for a sphere of size parameter 5.213 and index 1.55 (no source was opened for it),
and the sum's mean over the sphere comes to 1.000 and 1.001. The sum stops at a radius of 12 µm; carried
on to 40 µm the 1.3 row's mean cosine is 0.66. The paper prefers such a sum near the sun and warns that it is poor behind, where real
particles are not spheres.

**Most of the lobes cross the tree's between 20° and 30° from the sun**, which is where the zenith stands
with the sun 60° to 70° up; the two most forward one-term ones cross it later, 0.76 at 32° and 0.79 at
44°. A less forward lobe is lower inside the crossing and higher outside it, so it dims the zenith
under a 70° sun and brightens it under a 50° one: one change pulls both gaps the right way. It also
brightens the zenith under a 30° sun, where there is no gap. From 40° to 90° the tree's is the lowest lobe
of the table or next to it.

## A sky measured beside its aerosol

- **The nearest thing to the tree's own test is Bruneton's.** Eight models and a reference solver with
  every order of scattering are set against one measured day (81 directions, 17 times from 9h30 to 13h30;
  the sun is printed as 49° up at 10h15 and 69° at 13h15). The air is of the tree's own
  form: 8 km and 1.2 km heights, Cornette and Shanks' lobe. **No aerosol was measured that day**; it was
  found by fitting the solver to the sky, which gave **g = 0.70**
  (the error nearly flat from 0.68 to 0.73), an exponent of 0.8 and a depth of about 0.065 at 550 nm.
  That depth and exponent are the tree's at a turbidity of 1.6; its 0.76 lies outside the flat range.
  Every model there, the reference too, is too *dim* very close to the sun, for want of a strong forward
  peak. The share scattered was set at 0.8 and not fitted; the tree's is 0.9.
- **A zenith can be computed well when its aerosol is known.** At Valladolid (Herrero-Anta 2023) a zenith
  radiometer with a field under 2° was calibrated against simulations fed by a sun photometer's aerosol.
  The factors differ from a laboratory sphere's by +1.4, −6.5, −6.7 and −5.9 % at 440, 500, 675 and
  870 nm, the sphere's own uncertainty being 5 %. **Its readings with the sun over 60° up were thrown
  away**: they ran high, put down to stray sunlight in the instrument. The first gap lies exactly there.
- **An absolute sky near the zenith at Cabauw** (Wagner 2015, 24 June 2009, looking 85° up, the sun 0° to
  40° up, 315 to 455 nm): of four one-term lobes tried, 0.60 to 0.85, the depth found with 0.60 agreed
  with the sun photometer's and that with 0.85 was far off. No high sun.
- None of the three prints a zenith in figures with its aerosol under a sun of 50° to 70°, so the tree's
  sky is not set beside a measurement in the same air here.

## What the published relations assume

- **The ground.** Neither Darula and Kittler nor Igawa names a reflectance: a search of both texts for
  the ground, albedo, reflection and snow finds none. The tree's eight cases take 0.3.
- **The meter's field.** Neither gives it. Maryland's took in 15° of sky, by
  [the earlier page](clear-sky-zenith-grounding.md#the-sources).
- **The turbidity.** The standard's is luminous and taken from the beam; the tree's is carried over by
  its own beam.
- **The sun's height.** The standard's types rest on scans at Tokyo, Berkeley and Sydney. Its
  typical values are given with no place named; the station data the paper prints are Bratislava's, where
  the sun never reaches 70°. **Igawa left out every reading within 20° of
  the sun** when fitting the sky's shape. With the sun 70° up or more the zenith is inside that circle,
  so that shape says nothing of it; the zenith's own regression is another fit, by minute readings.

So both relations are weakest under the high sun of the first gap, and the second gap, at 50°, stands
on firmer ground.

## The higher orders of scattering

The tree adds every order past the first as one even term that does not know the lobe. By its formulas
that is 15 to 44 % of the eight zeniths and 28 to 35 % of the level light:

| Turbidity, sun | Zenith, cd/m² | molecules once | aerosol once | higher orders | of the level light |
|---|---|---|---|---|---|
| 1.6, 30° | 1,536 | 748 | 171 | 617 | 28 % |
| 1.6, 50° | 2,547 | 1,010 | 667 | 870 | 32 % |
| 1.6, 66° | 4,768 | 1,191 | 2,570 | 1,007 | 35 % |
| 1.6, 70° | 6,032 | 1,226 | 3,775 | 1,032 | 35 % |
| 2, 30° | 1,738 | 713 | 267 | 758 | 28 % |
| 2, 50° | 3,091 | 966 | 1,059 | 1,066 | 31 % |
| 2, 66° | 6,471 | 1,140 | 4,098 | 1,233 | 33 % |
| 2, 70° | 8,460 | 1,173 | 6,025 | 1,262 | 33 % |

- **The amount is of the published size, and the comparison is loose.** Bruneton finds that the first order
  alone leaves the measured sky's light a third short. His ground is grass and his light 360 to 720 nm
  unweighted; the tree's figures are luminance over a ground of 0.3, and over 0.10 they fall to 21 to 23 %.
- **The spread over the sky is close, and what is left does not single out the higher orders.** De Bary
  and Eschelbach solved every order at 550 nm, turbidity 2, along the circle at the sun's
  own height. The first order's share of the light there, theirs and the tree's:

| Sun, ground's albedo | 10° from the sun | 30° | 60° | 90° |
|---|---|---|---|---|
| 40°, black: theirs / the tree's | 0.94 / 0.97 | 0.84 / 0.89 | 0.74 / 0.71 | 0.65 / 0.61 |
| 30°, black | 0.92 / 0.97 | 0.82 / 0.88 | 0.71 / 0.70 | 0.63 / 0.61 |
| 20°, black | 0.89 / 0.97 | 0.80 / 0.88 | 0.68 / 0.70 | 0.60 / 0.61 |
| 40°, 0.25 | 0.90 / 0.95 | 0.77 / 0.80 | 0.62 / 0.55 | 0.50 / 0.45 |

  The tree's first order has a larger share near the sun and, with the sun 30° or 40° up, a smaller one
  from 60°.
  **Two things could do that, and the shares do not part them.** The higher orders may be too even: true
  ones keep some of the lobe, and putting that right would *brighten* the sky within 30° of the sun, the
  wrong way for the first gap. Or the first order differs: the source's aerosol is spheres that absorb
  nothing, with a lobe it does not print, and a lobe as low at 90° as the tree's lowers the share there by
  itself; by the tree's own formulas the measured 0.26 and 0.35 would make up about what is missing there
  with the sun 40° up. The comparison is at the sun's height and not at the zenith, with suns no
  higher than 40°, and the row at 0.25 rests on the source's recognised text.

## The trials

**A hand sum of the formulas, nothing run in the engine.** The eight cases are the earlier page's: a
regional albedo of 0.3, 48 steps a ray, the level light over the half dome. The sum is kept in parts, so
only the thing named changes; the depth, the heights and the turbidity asked of the standard stay. Its
first line gives the earlier page's figures again within 0.2 %. Each cell reads the sun at 30°, 50°, 66°
and 70°. "Level" is the level light over the first line's. **Every value is a published one but the
tree's own 0.76, tried as one term, and every trial made is here.**

| Trial, its source | Zenith over the standard's, T 1.6 | T 2 | Zenith / level over the standard's, T 1.6 | T 2 | Level |
|---|---|---|---|---|---|
| **The tree**: Cornette and Shanks, 0.76 | 1.02 0.86 0.93 1.01 | 0.99 0.90 1.09 1.23 | 0.87 0.78 0.82 0.88 | 0.81 0.76 0.89 0.99 | 1 |
| The same, 0.70, Bruneton's fit | 1.05 0.91 0.96 1.00 | 1.04 0.97 1.13 1.22 | 0.91 0.84 0.86 0.89 | 0.87 0.83 0.94 0.99 | 0.98 to 0.99 |
| 0.68, his range's low end | 1.07 0.92 0.96 0.99 | 1.06 0.99 1.13 1.20 | 0.93 0.86 0.86 0.88 | 0.88 0.86 0.94 0.98 | 0.97 to 0.99 |
| 0.73, its high end | 1.04 0.88 0.95 1.01 | 1.02 0.93 1.12 1.23 | 0.89 0.81 0.84 0.89 | 0.84 0.80 0.92 1.00 | 0.99 to 1.00 |
| One term, 0.79, humid mean (Andrews) | 1.04 0.85 0.87 0.95 | 1.02 0.89 1.02 1.14 | 0.89 0.78 0.78 0.83 | 0.84 0.76 0.83 0.92 | 0.99 to 1.00 |
| One term, 0.76, the tree's number | 1.06 0.87 0.90 0.95 | 1.05 0.92 1.05 1.15 | 0.92 0.81 0.80 0.84 | 0.87 0.80 0.87 0.94 | 0.98 to 0.99 |
| One term, 0.71, dust (Horvath) | 1.10 0.91 0.91 0.94 | 1.10 0.98 1.06 1.13 | 0.96 0.85 0.82 0.84 | 0.93 0.85 0.89 0.93 | 0.96 to 0.98 |
| One term, 0.65, ambient (Andrews) | 1.14 0.95 0.89 0.88 | 1.15 1.02 1.04 1.05 | 1.02 0.90 0.81 0.80 | 1.00 0.91 0.88 0.88 | 0.94 to 0.97 |
| One term, 0.60, dry (Andrews), Cabauw (Wagner) | 1.17 0.97 0.86 0.83 | 1.19 1.05 1.00 0.98 | 1.06 0.93 0.79 0.75 | 1.05 0.95 0.86 0.83 | 0.93 to 0.96 |
| One term, 0.56, no dust (Horvath) | 1.19 0.97 0.83 0.78 | 1.22 1.06 0.95 0.92 | 1.09 0.94 0.77 0.72 | 1.09 0.97 0.83 0.79 | 0.91 to 0.95 |
| BenZvi's, 0.7 and 0.5 | 1.10 0.93 0.92 0.94 | 1.10 1.00 1.08 1.13 | 0.97 0.87 0.83 0.84 | 0.93 0.87 0.90 0.93 | 0.96 to 0.98 |
| BenZvi's, 0.6 and 0.4 | 1.16 0.98 0.87 0.84 | 1.19 1.06 1.01 0.99 | 1.05 0.94 0.80 0.76 | 1.04 0.96 0.87 0.84 | 0.93 to 0.96 |
| Remote continental spheres, 1.5 (Jones) | 1.22 1.01 0.82 0.76 | 1.26 1.11 0.94 0.88 | 1.12 0.98 0.76 0.69 | 1.12 1.02 0.82 0.75 | 0.91 to 0.96 |
| The same, 1.3 | 1.14 0.96 0.83 0.78 | 1.16 1.04 0.95 0.91 | 1.02 0.91 0.75 0.70 | 1.00 0.93 0.81 0.76 | 0.94 to 0.97 |
| Ground 0 (de Bary) | 0.82 0.68 0.80 0.90 | 0.80 0.72 0.96 1.12 | 0.81 0.78 0.92 1.02 | 0.75 0.75 0.99 1.14 | 0.77 to 0.88 |
| Ground 0.03 (Wagner's low) | 0.84 0.70 0.81 0.91 | 0.82 0.74 0.98 1.13 | 0.82 0.78 0.91 1.01 | 0.75 0.75 0.98 1.12 | 0.79 to 0.89 |
| Ground 0.10 (Wagner's high) | 0.89 0.74 0.84 0.93 | 0.86 0.78 1.01 1.15 | 0.83 0.78 0.88 0.97 | 0.77 0.75 0.95 1.08 | 0.84 to 0.92 |
| Ground 0.20 (Kocifaj's model) | 0.95 0.80 0.88 0.97 | 0.93 0.84 1.05 1.19 | 0.85 0.78 0.85 0.92 | 0.79 0.76 0.92 1.03 | 0.92 to 0.96 |
| Ground 0.25 (de Bary) | 0.99 0.83 0.91 0.99 | 0.96 0.87 1.07 1.21 | 0.86 0.78 0.84 0.90 | 0.80 0.76 0.90 1.01 | 0.96 to 0.98 |
| Share scattered 0.8 (Bruneton) | 0.98 0.81 0.86 0.93 | 0.94 0.84 1.00 1.12 | 0.89 0.79 0.81 0.87 | 0.83 0.77 0.88 0.98 | 0.92 to 0.94 |
| His pair: 0.70 and share 0.8 | 1.01 0.86 0.89 0.92 | 0.98 0.90 1.03 1.11 | 0.93 0.85 0.85 0.87 | 0.88 0.84 0.93 0.98 | 0.90 to 0.93 |
| Share scattered 0.943 (Horvath) | 1.04 0.87 0.96 1.04 | 1.02 0.92 1.13 1.28 | 0.86 0.78 0.83 0.89 | 0.80 0.76 0.89 0.99 | 1.03 to 1.04 |
| His pair, no dust: one term 0.56 and 0.943 | 1.22 1.00 0.85 0.81 | 1.26 1.09 0.99 0.95 | 1.09 0.94 0.77 0.72 | 1.09 0.97 0.83 0.79 | 0.94 to 0.98 |

- **The first gap** (1.23) is moved most by the continental spheres, to 0.88 and 0.91, and by one term of
  0.56, to 0.92: past the standard and out the other side. One term of 0.60 leaves 0.98. The
  number fitted in the tree's own form hardly moves it, 1.22.
- **The second gap** (0.78 and 0.76) is moved most by the spheres of index 1.5, to 0.98 and 1.02. Every
  lobe tried raises it but the most forward one-term one, 0.79. They do it by the zenith: the level light,
  9 and 18 % over the standard's at 50°, loses about 1 % with 0.70 and 6 and 7 % at the most.
- **What those lobes make worse.** From 0.65 down they lift the zenith under a 30° sun, right today, to
  1.14 to 1.26, and drop the ratio under a 70° sun in the clearer air from 0.88 to between 0.69 and 0.80.
- **The ground does not reach the second gap**: from black to 0.3 the ratio at 50° moves by 0.01 to 0.02,
  since the ground lights the zenith and the level alike. A darker ground widens the zenith's own
  shortfall there.
- BenZvi's functions were fitted beyond 32° from the sun, so with the sun 66° and 70° up their zenith is
  outside what was measured.

## What is and is not shown

**Shown, by reading and arithmetic**: the tree's lobe is more forward than its number says; it scatters
less at 90° than either measured mean of Horvath's, by half and more; the published range of lobes is
wide enough to cover either gap taken alone.

**Not shown: a fault of the model.** Only a measurement in the same air shows one, and none read here
could be set beside the tree's in figures. A fit's disagreement with a fit is not that, and a trial that
lands on the standard's relation is not evidence for its lobe.

| Gap | The likeliest cause by published work | How sure |
|---|---|---|
| High sun, bright | the lobe's height at 20° from the sun, 71 % of that zenith being the aerosol's first order (turbidity 2, 70°) and the measured asymmetries, put into one term, giving 5 to 7 there against 8 (no measured function's value at 20° was read); beside it the relation itself, which has little under such a sun | weak: the fit in the tree's own form does not remove it, a true forward peak would add to it, and truer higher orders might |
| 50° sun, low for its level light | too little light from the lobe between 30° and 90° from the sun | fair: the measured functions and the fit to a measured sky point the same way, with no measurement in the same air |

## What a later stage would try

Behind a switch the scene's sky or its provider carries, **off by default**; a scene that does not name
it draws exactly what it drew. In this order:

1. **The provider's number, 0.70 for 0.76.** It is the one value here fitted to a measured sky in the
   tree's own form and at the tree's own depth, which is why it comes first; it does not close the first
   gap. It is already data (`mie_extinction.w`), so the frame pays nothing. The city glow reads the same
   number, and the height of the sun at which its lamps switch is a constant that a test holds to this
   sky's light on level ground, so that test would have to be looked at again.
2. **A second term**, BenZvi's form, if the first is not enough. It needs one more number in the sky's
   parameters, and the same change in `sky.slang` and `sky_reference.h`. The lobe is worked at every step
   of a march: the frame's sky table is 192 × 108 rays of 32 steps, 663,552 evaluations a light, before
   the table of the air between. A few multiplications each by count, or once a ray if hoisted, the angle
   being the ray's; not measured.

Not proposed: the regional albedo, which is the scene's to state; the share scattered, which
Bruneton set and did not fit and which Horvath's photometers put at 0.93 and 0.94 for one mountain, near
the tree's 0.9; the higher orders.

**What the pictures must be.** No default of the sky moves without pictures seen side by side, and no
number alone moves it. One scene of open ground, `content/test-scenes/desert-erg` (turbidity 1.6, its
noon 66° up), off and on, at one *fixed* exposure, since the automatic one is metered from the sky and
would hide a change of level:

- **The pair that decides**: the sun 50° up, a wide view up the sky from the horizon opposite the sun to
  past the zenith. The second gap is there, the lobes differ most there, and what is asked is whether the
  sky away from the sun looks truer or only paler.
- **The pair that can refuse it**: the sun 70° up in a copy at a turbidity of 2.5, looking up with the
  sun just out of the view, for the glow round the sun; and the sun 30° up at 2, for a zenith grown pale.

Both are to be judged beside photographs of clear skies at a known sun. If a pair compares anything with
the bounce on, it pins `renderer.gi.cache_mib=1024` and `renderer.gi.young_rays=false` until R500 is
mended.

**The measurement that would settle the numbers** is a sky scanned in absolute units beside a sun
photometer's depth *and* its lobe, with the sun 50° to 70° up. The day Bruneton used has the scan
without the aerosol, and would still say which number the tree's own march fits; its data were not
opened here.

## What is not known

- The zenith's luminance measured in the same air as the tree's, at any of the four suns.
- The tables of the usual aerosol types, unread; the continental lobes here are a sum over published
  size modes and not a published table.
- A published pair of numbers for two Henyey and Greenstein terms, front and back: two searches found
  none that could be read. The two-term form here is BenZvi's.
- The lobe from 0° to 20° in figures. Horvath and Bruneton both have it far sharper than the formulas,
  and only its value at 0° is printed. It is outside both gaps and inside what a picture near the sun
  shows.
- How the higher orders part from an even term at the zenith under a sun over 40°.
- Whether the standard's relation is right to a tenth at 70°: its own two statements of a clear zenith
  part by a third.
