# Rain on stone, brick, wood, metal and cloth: what wetting does to a built surface (W408)

(2026-12-23, roadmap W408; read and derived, nothing run.) This page grounds **the wetness of every surface that is not the ground** before the code that draws it: how much darker each kind gets, what happens to its gloss, how fast it dries, and how high water climbs a wall that stands in it. The ground's own wetness is grounded and drawn already ([shore](shore.md#wet-ground), [wet ground](wet-ground-grounding.md), [terrain](../subsystems/terrain.md#wet-ground)) and is not read again here; the question for this row is whether the same rule holds on a wall.

The short answers:

- **Brick darkens as Lekner and Dorf's film says it should.** Over 23 bricks measured dry and wet, the wet luminance is 0.659 of the dry on average with a standard deviation of 0.197 from brick to brick; the ground's rule gives 0.571 for the same dry colours, and 0.643 once the reflection of the water's own top is counted. One rule serves.
- **Concrete pavers agree** (0.67 to 0.74 measured over four colours, 0.64 from the rule with the top).
- **The only number a kind needs is its porosity**, and porosities are well published: granite under 2 %, travertine 4 %, sandstone 29 %, limestone 35 %, brick 17 to 37 %, spruce 71 %, beech 55 %, woven cotton 63 to 71 %.
- **No measured wet-to-dry ratio was found for stone, wood, metal, a glaze or cloth**, and none is given.
- **No measured gloss or roughness of a wetted surface was found.** The ground's two roughness numbers are used and no new one is made.
- **The first stage of drying is the air's, not the material's**: 0.07 to 0.10 kg/(m² h) in still indoor air for a sandstone and for cloth alike. How soon a surface *looks* dry again was not found measured, so nothing dries yet.

## How the sources were read

Each source below is named by its subject and was opened as text on 2026-12-23 and its licence line was read on its own page; all are Creative Commons Attribution (CC BY). "Not opened" is said where a source is cited as another page of this tree cites it. Tables that came through as pictures were not read, and are said to be missing.

| Source | Read | What is taken |
|---|---|---|
| [Deterioration effects on brick masonry in the Venice lagoon: the façade of Santa Maria dei Servi](https://www.mdpi.com/2571-9408/6/2/70) (Heritage 6, 2023) | text and Table 2 | L* of 23 bricks, dried and wetted. How they were wetted, the illuminant and whether the specular part was in are not stated there |
| [Interlocking concrete block pavement, dry and wet albedo](https://www.mdpi.com/2071-1050/18/4/1876) (Sustainability 18, 2026) | text | albedo of four paver colours, dry and wet, by an albedometer on a roof; how they were wetted is not stated |
| [Albedo of pervious concrete](https://www.mdpi.com/2071-1050/15/10/8222) (Sustainability 15, 2023) | text; its plotted values not read | ranges dry and wet, 200 nm to 2.5 μm, soaked 24 h and wiped |
| [Rising damp in Venetian masonry](https://www.mdpi.com/2071-1050/15/1/76) (Sustainability 15, 2023) | text | height of the damp front in 25 cm brick walls over 20 days; a brick's porosity |
| [Drying of building materials](https://www.mdpi.com/2076-3417/14/2/578) (Applied Sciences 14, 2024) | text | open porosity of two bricks, a limestone, a travertine and mortars; the two stages named |
| [Evaporation from a sandstone core](https://www.mdpi.com/2306-5338/11/9/133) (Hydrology 11, 2024) | text | porosity, both stages' rates and the first one's length |
| [Granite as a building stone](https://www.mdpi.com/2076-3263/11/11/459) (Geosciences 11, 2021) | text | granite's porosity; that a wetter stone is darker, with no number |
| [Humidity-controlling ceramic bricks](https://www.mdpi.com/2073-4433/15/8/964) (Atmosphere 15, 2024) | text | evaporation of soaked tiles under a hot day's sun in a wind tunnel |
| [Porosity of spruce and beech](https://www.frontiersin.org/articles/10.3389/fpls.2022.872950/full) (Frontiers in Plant Science 13, 2022) | text | total porosity from density over a cell wall of 1.5 g/cm³ |
| [Modified iButtons: albedo of landscape elements](https://www.mdpi.com/2071-1050/11/24/6896) (Sustainability 11, 2019) | text | how long a hosed timber deck's reflectance stayed off its dry value |
| [Woven cotton by weave](https://www.mdpi.com/2073-4360/12/7/1570) (Polymers 12, 2020) | text and tables | porosity and thickness of twelve cotton cloths |
| [Drying performance of fabrics](https://www.mdpi.com/1996-1944/18/11/2655) (Materials 18, 2025) | text; its Figure 3 not read | drying rates in still standard air |
| Lekner and Dorf 1988; Levinson and Akbari 2001 (concrete) | not opened for this row, as cited on [wet ground](wet-ground-grounding.md) | the film's factor; nothing new |

## How much darker

**The rule the engine has.** Water over a rough surface sends part of the light that comes up from it back down, and each return is another chance to be absorbed. For a dry albedo `a` the wet one is `a D(a)` with `D(a) = 0.490946 / (1 − 0.474362 a)` (Lekner and Dorf, as cited on [wet ground](wet-ground-grounding.md)): a dark surface keeps half its light, a white one nearly all. The engine weighs it by the saturation times the porosity over 0.3, and wholly where water stands ([terrain](../subsystems/terrain.md#wet-ground)).

**Against 23 bricks.** L* became relative luminance by `Y = ((L* + 16) / 116)³`. An instrument may see the water's top as well as the brick under it; the last column adds its reflectance at normal incidence, 0.0201, to the wet albedo.

| | Measured wet / dry | The rule | The rule, with the top |
|---|---|---|---|
| Mean of the 23 | 0.659 | 0.571 | 0.643 |
| Standard deviation | 0.197 | 0.019 | 0.007 |
| Least and most | 0.410, 1.334 | 0.528, 0.611 | |

The mean is met: the rule is 0.088 under it, less than half of what one brick differs from the next, and 0.016 under it with the top. **The spread is not met and is not the rule's to meet**: bricks of nearly one dry colour (L* 61.1 and 61.0) went to 0.41 and 0.81, which is how wet each was and what its surface is like. One brick of the 23 grew brighter (1.33); it is kept in the mean. A picture that wants two walls apart says two wetnesses.

**Against concrete.** Whole solar band, so not only what the eye sees.

| Paver | Dry | Wet, measured | Ratio | The rule with the top |
|---|---|---|---|---|
| Light grey | 0.28 to 0.29 | 0.19 | 0.67 | 0.18 (0.64) |
| Dark grey | 0.21 to 0.23 | 0.15 | 0.68 | 0.14 (0.64) |
| Red | 0.25 to 0.27 | 0.19 | 0.73 | 0.17 (0.64) |
| Wavy grey | about 0.27 | 0.20 | 0.74 | 0.17 (0.64) |

Pervious concrete, soaked for a day and wiped, went from 0.20–0.35 to 0.10–0.20, about 0.15 whatever its porosity; the rule with the top gives 0.13 to 0.23. That the wet value there did not follow the porosity agrees with water standing on a rough surface weighing whole.

**By kind.**

| Kind | Porosity, published | Darkening |
|---|---|---|
| Brick | 17.5 % and 32.6 % (two bricks), 37 % (another wall's), 35 % (a porous fired tile) | measured, above |
| Sandstone | 29 % (one quartz sandstone) | **no ratio found**; the rule by its porosity |
| Limestone | 35.2 % (one soft stone); a travertine 3.91 % | **no ratio found**; the rule by its porosity |
| Granite | at most 1.7 % in the fresh stones of the review, not above 4.6 % | **no ratio found**; damp it hardly changes by the rule, and under standing water it darkens as any rough surface |
| Wood | spruce 71.4 %, beech 54.7 % | **no ratio found**. The porosity is past 0.3, so the rule gives it the whole factor; whether wood's colour, which is absorbed inside its walls, follows a film's factor is not checked by anything read here |
| Cloth | cotton 63.0 to 71.3 % by weave | **no ratio found**, the same doubt |
| Metal, a glaze, paint, polished stone | none to speak of | none by the argument below; **no measurement found** |

**A surface with no pores and no roughness under the film does not darken.** The factor is light sent back onto a *diffuse* surface by the water's top. A metal has no diffuse part. A glaze or a varnish already is such a film, of a higher index than water, so its colour as measured dry has that in it. What changes is the top: the film lies level where the surface under it was rough. This is an argument and not a measurement.

## What the gloss does

A film with a level top mirrors as water does, 2 % at normal incidence, whatever is under it; a damp surface with no standing water has no such top. No opened source gives a wetted wall's gloss units, lobe width or roughness. So **no number is made here**. The ground's are used as they stand: a damp porous surface keeps 0.7 of its roughness, and standing water, which begins at a saturation of 0.85, takes it to 0.05. The ground's own pages say where each came from, and that neither is a measurement of a wall.

Water on a metal, a wax or a new paint draws up into drops instead of lying as a film. No figure was read and no drop is drawn.

## How fast it dries

Drying goes in two stages. While water still reaches the surface it leaves at the rate the air allows; when the front falls back into the pores the rate falls with it.

| What | Air | First stage | Later |
|---|---|---|---|
| Sandstone core, 4 cm, porosity 29 % | 17.4 °C, 42 % RH, indoors | 1.8 to 2.5 mm a day (0.075 to 0.104 kg/(m² h)), about 3 days | 0.1 to 0.2 mm a day |
| Cloth, wetted through, both sides free | 20 °C, 65 % RH, 0.1 m/s | 1.6 ± 0.2 g/(m² min) (0.096 kg/(m² h)) | not read |
| The same, one side free | the same | 1.1 ± 0.2 g/(m² min) (0.066 kg/(m² h)) | not read |
| Soaked fired tiles | a hot city's day with sun, in a wind tunnel | 0.42 to 0.63 kg/(m² h) at noon | stayed 5 to 8 °C cooler for 20 to 30 h |
| Building materials of 17 to 35 % porosity, 4 cm bars | 21 °C, 50 % RH | the two stages seen, rates not read | followed for 31 to 41 h |
| A timber deck hosed for an hour before dawn | a day in January, outdoors, its air not taken | the wet look gone about 9 h after the water came on | |

**In orders of magnitude**: cloth in hours, a hosed deck within a day, a soaked brick or stone in days, and in one air the first stage is the same for all of them within a factor of 1.6. So what tells them apart is how much water each holds, not a rate of its own.

**What stops a drying clock here.** The numbers above are how fast water *leaves*. What a picture needs is how long the *surface* stays dark, which is when the first stage ends for the little a shower puts in a wall. No source read gives that for stone, brick or wood: the soaked cores say days, and a wall after a shower is not a soaked core. A rate a kind would be invented, so drying is the next stage's, after that figure is found.

## The band above water

A wall standing in water is wet above it, because its pores lift the water until evaporation from the face takes as much as rises. In 25 cm brick walls at 22 °C and 40 to 60 % RH the front stood at about 8 cm after two days and crept 0.4 cm more in the next eighteen in one test and at about 32 cm after twenty in another, where the authors' simulation of a bare wall gave 17 cm; with a plaster over the face it stood at 25 to 28 cm (22 to 39 cm simulated). **The spread between like walls is the size of the height itself**, so a scene states its band and no default is given. The way it fades upward was not read for a wall; the ground's fringe ([shore](shore.md#wet-ground)) is used, and that is a choice.

## What the code takes

- The ground's one rule, with nothing changed in it: `wet_ground.slang`.
- A porosity a kind, only where a figure stands above: brick 0.326, sandstone 0.29, limestone 0.352, travertine 0.0391, granite 0.017, softwood 0.714, hardwood 0.547, cotton 0.63, and a sealed kind of 0. Brick's is one of the three printed and not their mean; past 0.3 they draw the same. Basalt, marble, bark, thatch, leather, wool and plaster have none here, so an author who wants one states a number.
- **No porosity stated, no change**: a surface nobody described stays as it was.
- No drying rate, no default height of a band, no new roughness.

## Not settled

- A wet-to-dry ratio for sandstone, limestone, wood and cloth in visible light, on samples whose dry colour is printed too.
- A gloss or a roughness, dry and wet, of any of them.
- The time from the end of a shower to a dry-looking face, by material and air.
- Whether the bricks' spread (0.41 to 1.33) follows their porosity: the 23 bricks' porosities were not printed.
