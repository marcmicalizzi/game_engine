# A wall's debris supply by its temperature (G193)

Sources read 2026-12-22 for `DepositLayer::climate`
([rocks: A supply read from the site](../subsystems/rocks.md#a-supply-read-from-the-site)): one
`supply_m` over a kilometre and a half of relief lays the same talus under a crag in the meadow and
under a summit wall, and with a `climate` a face's share of the supply follows its wall's mean annual
temperature. Built 2026-12-24, and its cases hold the rule to this page's numbers, not the numbers to
their papers. Nothing was measured on a mountain's ground, and no picture was made.

**How the sources were read.** Through a tool that answers questions about a paper and does not show
its text, so nobody on this project has yet seen these numbers in their papers. Two markers say where
each stands, here and in the code:

- **SOURCE-TO-VERIFY**: a source was found and says this by the tool's answer. Its key is beside it.
- **SOURCE-OWED**: no source was found. The value is a choice.

**No scene names a climate, with the defaults or with numbers of its own, until each number is checked
against its paper.** A case in `deposits_site_tests.cpp` refuses one in `content/test-scenes`, and the
change that has checked the numbers takes it out; a scene kept outside this repository is held by this
sentence alone.

## How strong the case is

Frost breaks rock mostly by ice growing in its cracks while the rock stands a few degrees below
freezing, and models built on that put the most cracking in a band of height. One face measured in
detail agrees (Mair 2020), and so does one valley (Draebing 2022).

**Two surveys of many walls found no such pattern.** Twenty-seven erosion rates across the Alps show no
relation to height, aspect or rock temperature (Dennis 2023, which its authors call preliminary), and
40 cliffs in the Sierra Nevada show no strong one to height, aspect or slope: there the rock's strength
ruled (Moore 2009, abstract). Nor is the mechanism settled: in one laboratory study cycles of freezing
and thawing opened a dense limestone's cracks more than steady frost did, which its authors say runs
against the field (Mayer 2024).

So a climate is an author's choice of a plausible pattern and not a law every mountain obeys. It is
off unless a layer names one, and `outside`, what a wall far from the band still sheds, is kept mild
for this reason.

## The wall's temperature

The rule is `air + aspect_c × (1 + tilt)`, with `tilt` the unit normal's horizontal part toward the
equator: nothing on a vertical wall facing the pole, `aspect_c` facing east or west, twice it facing
the equator.

| Quantity / rule | Source | Value used / trade |
|---|---|---|
| Air by height | SOURCE-TO-VERIFY: 6 °C/km between two Swiss stations at 1,605 and 2,910 m (Draebing 2022), and used on the Eiger (Mair 2020). On two slopes in the Pyrenees, 5.5 and 6.0 for daily maxima, 2.8 and 4.0 for minima (Pyrenees 2020). [The site's page](site-and-ecotope.md) has 0.006 K m⁻¹ from another source | `lapse_c_per_km` 6; 4 to 7 is a fair range outside the Alps |
| A sunny wall against a shaded one, at one height, yearly means | SOURCE-TO-VERIFY: up to 8 °C in the Alps and up to 5 at 43° S in New Zealand (both reported by Magnin 2019 from others), about 4 on vertical rock in British Columbia (Hasler 2015, abstract), 3.5 at 59° N and 1.5 at 70° N in Norway (Magnin 2019) | `aspect_c` 2.5, half of 5, a choice inside the range for middle latitudes; about 1.75 at 60° and 0.75 at 70° |
| Which of the two stands at the air's temperature | SOURCE-TO-VERIFY: the shaded one. Walls in Norway are 0 to 4 °C warmer than the air and only rarely a little colder (Magnin 2019); its north faces are 0.5 to 1.5 warmer (Czekirda 2023) | nothing added on a wall facing the pole, which is the low end of what was measured |
| Linear in the tilt | SOURCE-TO-VERIFY: rock temperature is fitted linearly on air temperature and potential radiation in the Alps, with an error of 1.6 °C (Boeckli 2012, abstract), and in Norway, about 1 °C per 100 W/m² (Magnin 2019) | the tilt stands for the year's radiation, which is symmetric about the equator's direction |

**Not the site's `sunward`.** The first draft of this row used it, plus and minus about the air's
temperature, which was wrong twice. The sign made a shaded wall colder than the air, which the
measurements do not show; and that axis is the south-west afternoon that plants feel, while a rock's
yearly mean follows the whole year's sun.

**Which way the equator is.** The site carries the latitude of the scene's sky
(`scene_gen::Site::latitude_deg`), and its sign is all the rule reads: south over 0, north under 0. At
exactly 0 neither way is toward the equator, and every wall is `aspect_c` over the air. A scene with
no sky, or whose sky names no latitude, is read at 30° north, the default of both, so a southern scene
has to name its latitude before it names a climate. Within the tropics the sun passes to both sides in
a year, the two faces should draw together, and the rule, which has one `aspect_c`, does not know it:
it steps at the equator, where the warm face and the cold one change places at once. No source read
here covers the tropics, and an author there sets `aspect_c` low, 0 for no aspect at all.

**The same on every compiler.** No angle is formed. The cosine between the wall's bearing and the
equator's is the north-south component of the unit vector down the slope, which the site gives, and
`tilt` is that component times the slope over the root of one plus its square: products, a quotient and
one correctly rounded root.

**The check.** On the Eiger the south-east face stands at +1.8 °C near 3,100 m and the north-west one
at -0.5 near 2,820 (Mair 2020, SOURCE-TO-VERIFY): 3.98 °C apart once brought to one height at 6 °C/km.
The rule gives 3.54, inside the regression's own error of 1.6. The south-west axis gives nothing, since
both faces lie square to it. `deposits_site_tests.cpp` holds the rule to this and to the range above.

## The band

| Quantity / rule | Source | Value used / trade |
|---|---|---|
| The cracking window, in the rock's own temperature | SOURCE-TO-VERIFY, and contested: -8 to -3 °C by convention, from Anderson (1998) as Sharma 2022 and Mair 2020 use it. Cracks in three Swiss walls opened between -9 and -1 (Draebing 2021), and a limestone cracked most at -10 to -7 in the laboratory (Mayer 2023) | Not a parameter. It sets the band below |
| The band's warm end, in the wall's yearly mean | SOURCE-TO-VERIFY: the arithmetic under this table, with the Eiger's yearly amplitudes of 8.1 and 10.7 °C; its walls at +1.5 and +1.8 crack and erode most (Mair 2020) | `frost_max_c` 2; 0 to 3 by amplitude |
| The band's cold end | SOURCE-TO-VERIFY, the band's weakest number: modelled cracking in a Swiss valley rises to about 3,000 m and is lower at 3,150, where walls average between about -1 and -3 °C, for want of water (Draebing 2022; the temperature is this page's reading of two of its results together) | `frost_min_c` -3. **Open**, below |
| How soon it stops | Warm side, SOURCE-TO-VERIFY: the same arithmetic ends cracking at a mean of about 5 to 8 °C. Cold side, SOURCE-OWED | `soft_c` 4, so the warm side ends at 6 °C |
| The share far outside the band | SOURCE-OWED: no measurement in and out of the band on one rock with all else equal. Nearest, on the Eiger's limestone, a modelled ratio of 0.47 to 0.59, and a measured one of about 0.2 between three sites (Mair 2020). The surveys above see no contrast, a ratio of 1. All of these are on the cold side or mixed | `outside` 0.5, a choice within 0.15 to 1. The first draft's 0.34 set a basalt's retreat over a limestone's and is withdrawn |
| One `outside` for both sides | SOURCE-OWED: the causes differ, a warm wall seldom freezing hard enough and a cold one lacking water, and nothing says the two should be equal | one number, a choice |
| The band's shape | SOURCE-OWED: published curves are peaked, some twice, and differ by model | a plateau with smoothstep ends, which claims less than a peak would |

**The warm end's arithmetic.** Let a wall's year be a sine of amplitude A about its mean. It spends most
time between -8 and -3 when its coldest day just reaches -8, a mean of A - 8, and none once its coldest
day is over -3, a mean of A - 3. For 8.1 °C those are 0.1 and 5.1; for 10.7 they are 2.7 and 7.7. The
daily swing is left out and would move the end further into the warm.

**The cold end is open**, a question for the project's owner. No source read here names one. The other
choice is -5 °C or colder, which leans on a plain count of time spent in the window: that peaks at means
of -10 to -5 (Sharma 2022) and has no water in it, and with it the coldest summits shed almost as much
as the walls below them. -3 follows the models that ask for water as well as cold, so high summits shed
less. Neither is safe: the Eiger's wall at -0.5 °C already cracks only about half as well as its warmer
ones (Mair 2020).

**What it lays.** With the defaults, a shaded vertical wall sheds its whole supply from about 330 m
below the height where the air's yearly mean is 0 °C to 500 m above it, and a sunny one from 500 to
1,330 m above it. That sunny faces shed higher up follows from their temperatures; no survey of talus
was found that measures it, and one group expects more from cold north faces in the Alps (Mayer 2023).

## Where it was traded

The published models carry a yearly and a daily wave into the rock and weigh the temperature's gradient
by the water that can reach it, a loop over time and depth for every sample. The band is one number a
sample. What that loses is the year's swing: over the globe, cracking follows the yearly amplitude far
more closely than the mean (Sharma 2022). Within one mountain range the amplitude varies little enough
for the mean to order the walls. Between climates it does not: a continental scene's band belongs
warmer and a maritime one's colder, about a degree for each degree of amplitude, and an author moves it
by hand. No triangle is added: a patch's budget is its own whatever its supply.

**What it does not do**, the largest first:

- **The time since the ice left.** In one valley, walls free of ice since the last glacial retreat
  0.04 mm a year and those freed after 1964, 5.69 (Draebing 2022). A layer says it with `supply_m`.
- **The rock's strength and the way its joints lie**, the best predictors among the Sierra Nevada's
  cliffs. A formation's beds name their rock and not its rate.
- **Permafrost thaw and water in the joints**, except as the band's cold end stands for them.
- **Snow**, which where it lies warms a steep wall by 1.3 to 2.5 °C (Haberkorn 2017, abstract).

## Sources

All the numbers above are SOURCE-TO-VERIFY against these. "Text": the tool worked from the article's
full page; "abstract": from its abstract alone. A field the reading did not note is said to be missing
and is filled when the paper is opened.

| Key | Source | Licence | Read |
|---|---|---|---|
| Boeckli 2012 | Boeckli, Brenning, Gruber, Noetzli (2012), A statistical approach to modelling permafrost distribution in the European Alps, The Cryosphere 6: 125-140, doi:10.5194/tc-6-125-2012 | CC BY 3.0 | abstract |
| Czekirda 2023 | Czekirda et al. (2023), on rock wall permafrost in Norway since the Little Ice Age (exact title and DOI missing), The Cryosphere 17: 2725-2754 | CC BY 4.0 | text |
| Dennis 2023 | Dennis, Scherler (2023), Controls on bedrock hillslope erosion in the European Alps, EGU General Assembly, EGU23-16464 (DOI missing) | CC BY 4.0 | abstract |
| Draebing 2021 | Draebing (2021), Identification of rock and fracture kinematics in high alpine rockwalls under the influence of elevation, Earth Surface Dynamics 9: 977-994, doi:10.5194/esurf-9-977-2021 | CC BY 4.0 | text |
| Draebing 2022 | Draebing, Mayer, Jacobs, McColl (2022), Alpine rockwall erosion patterns follow elevation-dependent climate trajectories, Communications Earth & Environment 3: 21, doi:10.1038/s43247-022-00348-2 | CC BY 4.0 | text |
| Haberkorn 2017 | Haberkorn et al. (2017), Distributed snow and rock temperature modelling in steep rock walls using Alpine3D, The Cryosphere 11: 585 (DOI missing) | CC BY 3.0 | abstract |
| Hasler 2015 | Hasler, Geertsema, Foord, Gruber, Noetzli (2015), on British Columbia (title missing), The Cryosphere 9: 1025-1038, doi:10.5194/tc-9-1025-2015 | CC BY 3.0 | abstract |
| Magnin 2019 | Magnin et al. (2019), Permafrost distribution in steep rock slopes in Norway, Earth Surface Dynamics 7: 1019-1040, doi:10.5194/esurf-7-1019-2019 | CC BY 4.0 | text |
| Mair 2020 | Mair, Lechmann, Delunel, Yesilyurt, Tikhomirov, Vockenhuber, Christl, Akcar, Schlunegger (2020), The role of frost cracking in local denudation of steep Alpine rockwalls over millennia (Eiger, Switzerland), Earth Surface Dynamics 8: 637-659, doi:10.5194/esurf-8-637-2020 | CC BY 4.0 | text |
| Mayer 2023 | Mayer, Eppes, Draebing (2023), EGU General Assembly, EGU23-5126 (title missing), doi:10.5194/egusphere-egu23-5126 | CC BY 4.0 | abstract |
| Mayer 2024 | Mayer, Deprez, Schroeer, Cnudde, Draebing (2024), Quantifying frost-weathering-induced damage in alpine rocks, The Cryosphere 18: 2847-2864, doi:10.5194/tc-18-2847-2024 | CC BY 4.0 | text |
| Moore 2009 | Moore, Sanders, Dietrich (2009), on cliffs of the Sierra Nevada (title missing), Earth Surface Processes and Landforms 34: 1339-1352, doi:10.1002/esp.1821 | not stated where it was read; its finding is cited and no number of its measurements taken | abstract |
| Pyrenees 2020 | Elevation Effects on Air Temperature in a Topographically Complex Mountain Valley in the Spanish Pyrenees (2020; authors missing), Atmosphere 11: 656, doi:10.3390/atmos11060656 | CC BY | text |
| Sharma 2022 | Sharma, Mutz, Ehlers (2022), The effects of late Cenozoic climate change on the global distribution of frost cracking, Earth Surface Dynamics 10: 997-1015 (DOI missing) | CC BY 4.0 | text |

**Still to read**, each as a PDF, which the tool could not open:

- Hales and Roering (2007), Journal of Geophysical Research 112: F02033, doi:10.1029/2006JF000616, the
  cracking curve against the yearly mean. Its terms are read before a number is taken from it.
- Magnin et al. (2015), The Cryosphere 9: 109-121 (CC BY 3.0), the Aiguille du Midi by aspect, and
  Boeckli 2012's own coefficients: the two that would settle `aspect_c` and the form of its term.
- Hales and Roering (2005), Geology 33: 701-704, scree by elevation, which would test the band on talus
  itself. Its terms were not seen.
