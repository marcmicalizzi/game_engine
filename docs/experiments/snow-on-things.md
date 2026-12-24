# Snow on things: what lies on a slope, a roof and a branch

2026-12-23, roadmap W410 (snow on things), its first stage. What is published about how much snow a surface holds by how steep it stands, read before the cover on mesh materials was written, and which of those figures the cover takes ([renderer](../subsystems/renderer.md#snow-on-things)). Nothing here was measured by the project and nothing was run. A table marked *derived* is arithmetic over the figures beside it. A figure no opened source gave is marked **waiting**, and the engine holds no number for it.

## How much lies, by slope

**A slope holds snow up to a thickness, and the thickness falls fast with the angle.** Bernhardt and Schulz's scheme for snow sliding down mountains gives every slope a holding depth, and what falls over it goes to the ground below. Vionnet et al. (2021) use its default form and state what it holds, taken perpendicular to the slope:

| Slope | 30° | 45° | 60° | 75° |
|---|---|---|---|---|
| Held, perpendicular to the slope | 3.08 m | 1.11 m | 0.45 m | 0.15 m |

They add that it depends on the angle alone, and not on the ground's small-scale roughness. A fall of depth D on level ground lays D cos θ perpendicular to a slope of θ, so the share of a fall the slope can keep is at most min(1, held / (D cos θ)). *Derived*:

| A fall of, on the level | 30° | 45° | 60° | 75° |
|---|---|---|---|---|
| 0.25 m | 1 | 1 | 1 | 1 |
| 0.5 m | 1 | 1 | 1 | 1 |
| 1 m | 1 | 1 | 0.90 | 0.58 |
| 2 m | 1 | 0.78 | 0.45 | 0.29 |

So by this rule a mountainside keeps the whole of an ordinary fall to 60° and past it, and only a deep pack is limited. It is a limit for a model's patches of a mountain, tens of metres across, and not for a boulder.

**Where a slope is bare, the sources disagree, and the disagreement is roughness.** Sommer, Lehning and Mott (2015) collect the critical angles others used: usually free of snow over 60° (Blöschl and Kirnbauer 1992); between 45° and 70° (Blöschl et al. 1991); 50° in the Swiss Alps (Witmer 1984); little or none over 50° (Winstral et al. 2002; Gruber Schmid and Sardemann 2003). None of those was opened; the angles are as that paper cites them. Against them it sets laser scans of rock faces that found no decrease of depth to 70° (Haberkorn et al. 2015) and snow on ground of 80° (Wirz et al. 2011), and its own face, 50° on average with ledges:

- the winter's added depth fell with the slope to about 50° and stayed near 10 cm from there to 90°;
- the depth levelled off from about 60°, at about 0.25 m;
- the parts over 60°, more than a quarter of the area, took about 15 % of the snowfall and held about 10 % of the snow.

Their reading is that ledges hold it: snow and rime cling only for a time to smooth rock near the vertical. A mesh's ledges are its own triangles, each with its own up-turn, so a cover that asks each place how far it faces up finds the ledges by itself.

**New dry snow against wet.** The same paper cites Blöschl et al. (1991) for a maritime climate's warm snow building more easily on very steep ground than a cold climate's, because cold snow bonds to itself more slowly. No opened source gives the share of a fall held by slope for dry snow and for wet apart: **waiting**.

**What the ground does today.** The mask level's snow ([ground materials](ground-materials-grounding.md)) is whole on a slope to 52° and gone from 58° (`snow_max_deg` 55 with `slope_blend_deg` 3 either side), from the snow-safety literature's "about 60°", as cited on that page, not opened for this row. It lies inside the 45° to 70° above.

## At what angle it slides

**Loose snow's own angle of repose.** Willibald et al. (2020) poured it in the laboratory at six temperatures from −40 to −2 °C:

- spheres of ice at −40 °C, which hardly bond, stood at 21.2° and, smaller, at 21.6°; glass spheres at 19.7°;
- real snow, of rounded and of faceted grains, stands steeper: the grains' shape and their bonding each add to the spheres' angle, about equally;
- the angle hardly changes below −15 °C, rises above it, and rises most between −5 and −2 °C.

The angles for the real grains are in a figure that did not come as text: **waiting**. An angle of repose is poured snow's. A settled fall holds on far steeper ground, by the section above, because its grains have bonded; so the cover's end is not the angle of repose.

**On a roof the roofing decides.** Cao et al. (2024) tilted snow 3, 5 and 7 cm deep on four materials below −10 °C. On glass it never slid, to the vertical; concrete held it to the second-steepest angle; steel and a roofing membrane let it go first, at angles close to each other; and on all but the glass, deeper snow slid at a gentler angle. They cite Bartko and Baskaran for the average sliding angle on commercial roofing (membranes and painted metal sheet): **from 6° to 57°**. That paper was not opened. They also find the bond strongest near −5 °C, and cite others for 0 °C as the point where a roof starts to shed.

So one angle for "a roof" does not exist: the range is most of the quarter circle, and it belongs to the material. The engine takes it as **a material's own field with no value of its own**, and a material that states none keeps snow to the ground's angle.

**The reduction of a roof's load with its pitch.** Building codes state one, as a function of the pitch. Croce, Formichi and Landi (2021) test the European code's against nearly 1,300 loads measured on more than 200 Norwegian buildings, and find that it takes some load off roofs of 25° to 30° and more off roofs of 40° to 45°, there with a yearly chance of 0.08 to 0.4 that the real load is greater. The function itself is not in their text, and the one code whose own text was opened, an American state's of 1997, reserves all rights, so nothing in it is given here. **None is taken.** It would not have been the cover's in any case: it is a load for design, and a roof carrying half the load is still white.

## On a branch

Forest hydrology measures what a crown keeps out of a fall (its interception), by stand and not by branch.

- **How much of a fall.** Helbig et al. (2020): as much as 60 % of a winter's snowfall may be held in evergreen conifer forest, citing three earlier papers; their own sites' means are 42 % (spruce, Swiss Alps), 33 % (spruce and fir, Utah) and 66 % (spruce, French Alps), single measurements running from 0 to 100 %.
- **How it builds and stops.** The same page: the share kept rises at first, as snow bridges the gaps between needles and twigs, to a greatest value, then falls as the branches bend under the load.
- **How much in all.** Two models in use take the greatest load as proportional to the leaf area: 6.3 and 4.4 kg/m² per unit of leaf area index (Mazzotti et al. 2026, citing Boone et al. 2017 and an earlier paper of their own).
- **How far a branch bends.** Miller (1964) reports Watanabe and Ōzeki's weighed trees, two varieties of one Japanese conifer, by the branches' angle from the vertical and the load as water over the crown. The stiff one stood at 53° bare, 77° under 7 mm and 96° under 14 mm. The other stood at 76° bare, passed the horizontal at over 3 mm, and hung at 110° to 120° under 11 mm, its crown's area smaller by as much as a third. The engine's branches do not bend under snow, so a crown drawn white keeps its bare shape.
- **What takes it off.** Warmth and wind. The same paper: one model starts to unload where the canopy is warmer than 270.15 K (−3 °C); the other lets cold snow go over 10 days and melting snow over 2.4 hours.

None of these is a share of a branch's upper side that is white, and none is turned into one here. How much of a needle shoot or a bough is covered after a fall: **waiting**. The engine gives a material a field for it (`hold`, a share from 0 to 1) whose value, unless the scene states one, is 1: the cover the face's own angle gives, unreduced.

## Under shelter

- **Under a crown.** The greatest depth of a winter was on average 35 % less under the canopy than in the gaps, in a boreal forest of eastern Canada (the 2024 study below). In the open it was 12 to 28 % deeper than under canopy, with means of 1 to 1.6 m against 0.8 to 1.3 m, the first 10 m past the crowns counted apart as the transition, a width its authors set and did not measure (the 2021 laser scans below). A crown therefore thins the snow under it and does not keep the ground bare.
- **Under a roof's overhang, and in a rock's lee**: no opened source gives a figure. **Waiting.**
- **Drift and scour by wind** are named here and left. They move more snow than a shelter keeps off wherever the wind blows, and they need the wind's field.

## What the cover takes

1. **The ground's own rule, face by face.** A mesh's snow has to meet the ground's with no step, and one rule with one set of numbers is the only one that does: a cover with a better-founded angle of its own would be bare on a boulder's flank where the ground beside it, at the same tilt, is white. The snowline, its blend, its aspect and the slope's band are the scene's, each read from the field the ground reads.
2. **The band's width is the ground's**: 52° to 58°, for the same reason. On a boulder of 1 m radius it is 10 cm of surface, *derived* (6° of arc).
3. **A material's sliding angle** ends its cover sooner. It has no default, by the 6° to 57° above.
4. **A material's `hold`** scales its cover, 1 where nothing is stated, and 0 for what never keeps snow.
5. **What stands overhead and how open a face is** are two factors that are 1 until something measures them.
6. **The snow itself is the ground's layer**: its albedo by its grain, its lobe and its glints ([sand and snow](sand-and-snow-substrates-2026-11-02.md)), read from the same table entry.

Three numbers of the function are choices and no findings: the bare surface's height in the blend, 0.5, as a layer without a map stands; the up-turn of 1e-4 under which a face counts as vertical; and the ten million metres either way the snowline is held to, which only keeps its cell a whole number of 32 bits.

**Traded.** The cover follows the angle a face has now and not the fall that made it: no depth, no time since the fall, no temperature. Dry and wet snow differ only as a scene states different numbers for them. A thickness is the row's second stage.

## Sources

Every one below but the last was read as the text its own page returned, in part where the page was longer than one reading, and is under the Creative Commons Attribution licence as its own page states it. The last is a paper of the United States Forest Service, by an author it names as doing the work with the service, and prints no notice of copyright and no terms.

- V. Vionnet, C. B. Marsh, B. Menounos, S. Gascoin, N. E. Wayand, J. Shea, K. Mukherjee and J. W. Pomeroy, [*Multi-scale snowdrift-permitting modelling of mountain snowpack*](https://tc.copernicus.org/articles/15/743/2021/), The Cryosphere 15, 743–769, 2021. The holding depths, from its section 2.2.2. Bernhardt and Schulz (2010), whose scheme it is, was not opened.
- Sommer, Lehning and Mott, [on snow in a steep rock face of the Swiss Alps](https://www.frontiersin.org/articles/10.3389/feart.2015.00073/full), Frontiers in Earth Science 3, 73, 2015.
- Willibald et al., [*Angle of repose experiments with snow: role of grain shape and cohesion*](https://www.cambridge.org/core/product/B45F663C64F56568AFD2B9E2BFA113A6/core-reader), Journal of Glaciology 66(258), 658–666, 2020. Its figures and tables did not come as text.
- Cao et al., [the critical angle and the shear strength of snow on roofing](https://www.mdpi.com/2075-5309/14/4/1036), Buildings 14(4), 1036, 2024. The angles for concrete, steel and membrane are in a figure that did not come as text.
- Croce, Formichi and Landi, [*Probabilistic Assessment of Roof Snow Load and the Calibration of Shape Coefficients in the Eurocodes*](https://mdpi.com/2076-3417/11/7/2984), Applied Sciences 11(7), 2984, 2021.
- Helbig et al., [on snow interception by conifers](https://hess.copernicus.org/articles/24/2545/2020/hess-24-2545-2020.html), Hydrology and Earth System Sciences 24, 2545, 2020.
- G. Mazzotti, F. Vaccaro, A. Courteaud, M. Fructus, J. Magnusson, I. Gouttevin, J.-P. Nousu and M. Lafaysse, [*Assessing spatially distributed snow simulations with MEB-Crocus in subalpine forests through modelling experiments*](https://hess.copernicus.org/articles/30/7895/2026/), Hydrology and Earth System Sciences 30, 2026.
- [*How does a warm and low-snow winter impact the snow cover dynamics in a humid and discontinuous boreal forest?*](https://hess.copernicus.org/articles/28/2745/2024/), Hydrology and Earth System Sciences 28, 2745–2765, 2024.
- [*Tree canopy and snow depth relationships at fine scales with terrestrial laser scanning*](https://tc.copernicus.org/articles/15/2187/2021/), The Cryosphere 15, 2187, 2021.
- D. H. Miller, [*Interception Processes During Snowstorms*](https://research.fs.usda.gov/download/treesearch/28710.pdf), U.S. Forest Service Research Paper PSW-18, 1964. Read as the paper's own text, from the copy the fetch tool saved, and only its passages on loaded branches. Watanabe and Ōzeki (1964), whose measurements they are, was not opened.
