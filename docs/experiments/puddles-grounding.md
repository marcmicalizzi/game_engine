# Puddles: how deep, how wide, and how long

Status, 2026-12-23: the grounding of W409. Nothing here is a measurement of the engine. Its first stage takes the numbers of the last table ([standing water](../subsystems/terrain.md#standing-water)); it is written and not yet built.

W409 stands rain water in the small hollows of a ground: a road, a lane, a yard. This page holds what was measured about such water by other people: how much of it a surface holds, how deep and wide it stands along a kerb and in a rut, how fast it goes, and how a hollow is found and filled from heights. A number the code takes is in the last table with its source; a number nobody was found to have measured is said to be missing, and the code holds none for it, or is said to be this project's own choice.

## The short answers

| Question | Answer | Where |
|---|---|---|
| How much does a sound paved surface hold? | Tenths of a millimetre to about 2.5 mm, spread over the area | [Storage](#how-much-a-surface-holds) |
| How much does soil under grass or litter hold? | 2.5 to 7.6 mm, spread over the area | the same |
| How deep does it stand where it stands? | About a centimetre on a sound road, 2 to 3 cm in a rut or a rough patch, up to 10 cm against a kerb by one paper's design criterion | [Depth](#how-deep-it-stands) |
| How wide does it stand along a kerb? | 0.4 to 2.6 m for 1 to 20 litres a second, by the cross slope and the long slope | [The kerb](#along-a-kerb) |
| Does a cambered road's crown hold any? | Not from the cross slope: water leaves it. Ruts stopped holding water at a lateral slope of 6 to 8 % | the same |
| How long does it last? | A centimetre: hours to days into the air; minutes into sand, more than a day into clay | [Drying](#how-it-goes) |
| How wide is the damp margin round it? | **Not found measured** | [Not settled](#not-settled) |

## How the sources were read

"Text" is the page's own text as the fetch tool returned it. Nothing below rests on a table that was an image.

| Source | Read | Terms, as its page states them |
|---|---|---|
| EPA, *Storm Water Management Model*, the program's reference page (usepa.github.io/SWMM-GUI) | text, the first part | no notice on the page; a United States agency's own; its programme page calls the software open source and publicly available |
| *Runoff Losses on Urban Surfaces during Frequent Rainfall Events: A Review of Observations and Modeling Attempts*, Water 12(10) 2777, 2020 | text | CC BY 4.0 |
| Yan and others, the depth of water-filled ruts, PLoS ONE 15(12) e0243952, 2020 | text | CC BY |
| Water film on a road surface from a three-dimensional scan, Int. J. Environ. Res. Public Health 19(13) 7699, 2022 | text | CC BY |
| Gutter flow and its spread, Applied Sciences 12(21) 11196, 2022 | text | CC BY |
| Texas Department of Transportation, *Hydraulic Design Manual*, chapter 10, "Gutter Flow" | text; its equations are images and were not read | no notice on the page |
| Ruts of unpaved roads, Materials 9(11) 931, 2016 | text | CC BY |
| Puddles of a surface by the size of its cells, Water 7(5) 2293, 2015 | text | CC BY 4.0 |
| Simon-Gáspár, Soós and Anda, pan evaporation, Hydrol. Earth Syst. Sci. 26, 4741, 2022 | text | CC BY 4.0 |
| Evaporation of the Alqueva reservoir, Hydrol. Earth Syst. Sci. 24, 5973, 2020 | text | CC BY 4.0 |
| Lateral wetting from a furrow, Agronomy 13(9) 2267, 2023 | text | CC BY 4.0 |
| Barnes, Callaghan and Wickert, *Fill–Spill–Merge*, Earth Surf. Dynam. 9, 105–121, 2021 | text, the first part | CC BY 4.0 |
| Barnes, Lehman and Mulla, *Priority-Flood*, Computers & Geosciences 62, 117–127, 2014 | the paper's own text (arXiv 1511.04463), sections 1 to 3.3, from the copy the fetch tool saved | arXiv's non-exclusive distribution licence |

What the tree had already read is cited as its page cites it: "as cited on [live water](live-water-surface-grounding.md), not opened for this row".

## How much a surface holds

Hydrology calls it **depression storage**: the depth of rain, spread over the whole area, that fills the small hollows before any runs off. It is not the depth of a puddle: it is the volume of all of them divided by the area.

| Surface | Storage, mm over the area | Source |
|---|---|---|
| Impervious | 1.3–2.5 (0.05–0.10 in) | EPA, which cites ASCE 1992 |
| Lawn | 2.5–5.1 (0.10–0.20 in) | the same |
| Pasture | 5.1 (0.20 in) | the same |
| Forest litter | 7.6 (0.30 in) | the same |
| Traditional pavement | 0.2 and 1 | the review, Water 12 2777 |
| Asphalt, non-porous | 0.08 | the same |
| Pervious pavements | 0.07–0.58 | the same |
| Infiltrating concrete paving | 0.56–1.41 | the same |
| Stretches of residential road with kerbs | 0.5–10.5 (its Table 1; its running text once prints 0.07–10.5) | the same |
| 26 urban basins, first loss | 0–6.12, mean 0.85 | the same |

**It falls as the slope grows**, the review says of most of the studies it collects (one found no relation). Its printed formulas for the fall lost their exponents in the text that was read, so none is taken.

## How deep it stands

| Where | Depth of water | Source |
|---|---|---|
| Ruts of an asphalt road | −6.1 to 25.1 mm of water in ruts at most 20.2 mm (W-shaped) and 26.4 mm (U-shaped) deep, where the depth is the height from the lowest point to the point it spills over | PLoS ONE 15 e0243952 |
| A scanned road, cross slope 1.5 %, long slope 0.15 % | over 20 mm in the ruts, over 30 mm at most on the rough stretch | IJERPH 19 7699 |
| Ruts of an unpaved road, the ruts themselves and not water | means of 9.6, 10.3 and 11.0 mm; the deepest 17.5 mm; it cites 25.4 to 50.8 mm as what is allowed | Materials 9 931 |
| Against a kerb | 100 mm as the most a design lets stand, the paper's own criterion, for which it names no source (30 mm in a stricter one it cites) | Applied Sciences 12 11196 |

The rut paper gives the rule the engine takes: **water stands as deep as the height between the lowest point and the point it spills over**. It also gives what a cross fall does: at a lateral slope of 6 % the left U-shaped ruts held none, and at 8 % no rut did.

**Known only from a search engine's excerpt, and pinning nothing**: a sound road mainly within 10 mm; hardened surfaces 0.4 to 1 mm, mean 0.56; 221 tilled soils 0 to 13 mm; potholes graded at 25 and 50 mm deep and 100 to 750 mm across; ruts of forest machines 38 to 99 mm; the depth a car begins to float at, 2 mm. Each is the excerpt's, not the paper's behind it: none of those was opened.

## Along a kerb

A road falls from its crown to its kerbs, and what runs off collects in the triangle between the cross fall and the kerb. For a cross slope S_x, a long slope S_L, a flow Q in m³/s and Manning's n, the paper (Applied Sciences 12 11196) has

- Q = (3/8) · S_L^½ · z^(8/3) / (n · S_x), with z the depth at the kerb and T = z / S_x the spread;
- n = 0.016 for the flow along the gutter, as a usual roadway's (the Texas manual, for asphalt, prints 0.016 rough, 0.013 smooth, 0.016 broomed concrete);
- cross slopes of 1.5 % as the least that is practical, 1 % as "unreasonably low", and no more than 4 %;
- a spread of 1.8 m (half a lane) or 3 m (a shoulder) as what a design allows.

Worked from that formula at n 0.016 (arithmetic, not a measurement), spread T in metres / depth z in millimetres:

| Long slope | Cross slope | 1 L/s | 5 L/s | 20 L/s |
|---|---|---|---|---|
| 0.5 % | 1.5 % | 0.86 / 12.8 | 1.57 / 23.5 | 2.63 / 39.5 |
| 0.5 % | 2 % | 0.72 / 14.3 | 1.31 / 26.2 | 2.20 / 44.0 |
| 0.5 % | 4 % | 0.46 / 18.6 | 0.85 / 33.9 | 1.43 / 57.1 |
| 2 % | 1.5 % | 0.66 / 9.9 | 1.21 / 18.1 | 2.03 / 30.5 |
| 2 % | 2 % | 0.55 / 11.0 | 1.01 / 20.2 | 1.70 / 33.9 |
| 2 % | 4 % | 0.36 / 14.3 | 0.65 / 26.2 | 1.10 / 44.0 |

**That is flowing water.** Water that stands at a kerb is a sag's, or a length whose gully is blocked: the same triangle, level, with the volume it was given instead of a flow. For a volume V per metre of kerb the triangle gives z = (2 · V · S_x)^½: 5 mm of water from a lane 3.5 m wide (0.0175 m³ a metre) at 2 % stands 26 mm deep and 1.3 m wide, inside the measured range above and clear of the crown. The closing case is built on that arithmetic.

**The tree has no cambered road.** On this base no road type, camber, cross fall or kerb is stated anywhere: a street of a [city](../subsystems/city.md) is a width and a kerb's setback, and a [village](../subsystems/village.md)'s lane "has no camber and no ruts". The closing case is therefore a height fixture with a camber and a kerb, and the feature keys on heights alone.

## How it goes

**Into the air.** A Class A pan, 1.21 m wide and 0.25 m deep, lost 0.6 to 6.9 mm a day at winds of 0.9 to 1.6 m/s and a season's mean of 18.8 °C, and 3.0 to 3.8 mm a day in the mean (HESS 26 4741). A reservoir in southern Portugal lost 6.9 mm a day in June, 7.7 in July, 7.3 in August and 4.3 in September, near nothing at nine in the morning and 2.75 times the day's mean at four in the afternoon, faster as the air dried (HESS 24 5973). Ten millimetres is then about three days at 3.5 mm a day and a day and a third at 7.7. **Both are deeper than a puddle**, whose water follows the ground's heat; no measured rate of a puddle was found.

**Into the ground.** Saturated conductivity by soil, EPA's table (which cites Rawls and others 1983), and the time a centimetre takes at that rate (arithmetic: a unit gradient, no head, no crust):

| Soil | mm/h | 10 mm |
|---|---|---|
| Sand | 120 | 5 min |
| Loamy sand | 30 | 20 min |
| Sandy loam | 10.9 | 55 min |
| Silt loam | 6.6 | 1.5 h |
| Loam | 3.3 | 3 h |
| Clay loam | 1.0 | 10 h |
| Clay | 0.25 | 39 h |

Pavements, from the review: asphalt 0.007 to 0.01 mm/h, bituminous macadam about 0.36, cracked pavement 7 to 27. A sound road loses its puddles to the air; a lane of sand never keeps one.

**What the first stage takes from this section is nothing.** The amount is stated and constant; the clock that fills and dries it is a later stage, and these are its figures.

## Finding the hollows

**The filled surface.** Barnes, Lehman and Mulla define it (after Planchon and Darboux 2002, as cited there): the lowest surface W that is nowhere under the ground Z and from every cell of which a path that never rises leads to the edge of the grid. It is unique, so it does not depend on the order the cells are visited in. Their *Priority-Flood* finds it by flooding inward from the edges, always from the lowest cell reached so far. Where W is above Z the ground is a hollow, and W is the level it spills at.

**A hollow that is not full.** Barnes, Callaghan and Wickert give the level a volume V stands at: take the hollow's cells in rising order until those taken can hold V under the next cell's height; then level = (V + the sum of their heights) / their number, V in cell areas times height. What does not fit spills to the neighbour, and two full neighbours merge.

**The first stage keeps the outermost hollow only**, and this is a limit of it. The filled surface gives every point of a basin the basin's own rim, so a low place inside it, with a lower rim of its own, is not known as a hollow: the basin has one volume, one level and one test of its depth. Take a puddle 30 mm deep inside a basin 300 mm deep. Where the basin's water would stand over 100 mm at its lowest point, the whole basin is left dry and the puddle with it. Where it would stand 50 mm, the puddle holds water only if its floor is under that common level; standing higher, it is left dry however shallow the water, and the rain that fell on it is counted at the bottom. Nothing spills from one hollow to the next either. A world that needs puddles inside a basin needs a follow-up row.

**The size of the cell decides which puddles there are.** Water 7 2293 measured one surface whose storage went to nothing at 30 mm cells and another at 200 mm, and 2,235 puddles gone from one surface between cells of 2 and 3 mm. A map of cells a decimetre or more across holds a road's sags, ruts and kerbs, and none of the wet in a pavement's grain. That is the film of [wet ground](../subsystems/terrain.md#wet-ground), not a puddle.

## What the code takes

| Number | Value | From |
|---|---|---|
| The spill rule | the filled surface; depth is level minus ground | *Priority-Flood*; PLoS ONE 15 e0243952 |
| The level of a hollow part full, the outermost hollow only | (V + Σz) / n | *Fill–Spill–Merge* |
| The depth past which standing water is a body's and not a puddle's | 100 mm | **chosen by this project**: no source was found for a depth that parts a puddle from a pond. It is `k_standing_water_body_mm` (`systems/renderer/standing_water.h`), a constant today and not a setting. The same figure is the most one paper lets stand against a kerb, its own design criterion (Applied Sciences 12 11196) |
| The depth at which the film drowns the ground's grain | the shallow film's own 2 mm | [live water](live-water-surface-grounding.md), not opened for this row |
| Water's reflectance, the film's roughness, the soil's darkening | the wet ground's own | [wet ground](shore.md), not opened for this row |
| Absorption by depth | water's 0.340, 0.057 and 0.0064 per metre at 650, 550 and 440 nm: at most 7 % of the red over the two ways through 100 mm, so the stage draws none | Pope and Fry 1997, as cited on [live water](live-water-surface-grounding.md), not opened for this row |
| The fixture's cross slope, lane and amount | 2 %, 3.5 m, 5 mm | the kerb section; the amount is the case's own |

**The amount a scene states has no default.** The storage table is what a surface holds and not what has fallen on it, so an amount is always written.

## Not settled

- **The damp margin.** Nothing found measures how far the ground stays dark round a puddle. The nearest is irrigation: from a furrow, 105 mm of water wetted silty loam some 60 cm sideways in five to six days, and that paper cites 35 to 50 and 80 to 100 cm from others (Agronomy 13 2267). A furrow fed for hours is not a puddle, so how high above the water a margin reaches is this project's to choose, with no source behind it. No value for it exists today, as a constant or as a setting: `standing_water_damp` (`standing_water.slang`) answers none at every height, and no margin is drawn. The map would also cut one short: it keeps the ground's height above the level only at the dry points next to a wet one, so any margin would end about one lattice cell from the water, everywhere.
- **How fast a puddle dries**, and **how wide puddles are** on a real road: not found.
- **Mud.** The colour of a puddle's water is its suspended soil; no figure for a puddle was found, so the water is clear.
- **Water over a material's own relief.** No layer of a ground states its height map in metres, so the hollows between stones cannot be found from it; only the heights are read.
- **A puddle a shore's film reaches.** The puddle keeps its share of the pixel and its mirror, and the film takes its own share of the ground's highlight alone, whatever `renderer.ambient.highlight` is (W409 beside R540, 2026-12-30). That is by the arithmetic of the resolve: no case draws such a pixel yet.
