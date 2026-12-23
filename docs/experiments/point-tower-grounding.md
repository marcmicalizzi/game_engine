# The point tower: what its plate, its core and its stairs are held to (P28)

(2026-12-23, roadmap P28, the first of its four parts. Built behind a switch that is off; run on Clang 18 and GCC 13, **not yet on MSVC**.) The city's tall dwelling block was a slab: a corridor with flats on both sides, up to twice as long as it is deep. The other common form is the point tower: a plate near square, the stairs and cars in the middle, flats on all four sides. This page is what could be read about its dimensions, how each source was read, what was taken from it, and what no readable source gave. What the generator does with it is [city](../subsystems/city.md#the-point-tower).

## How the sources were read

The publishers' own pages were out of reach (the network used allowed none of them), so the texts below were read in full-text copies kept on GitHub, at the commits named. The clauses quoted are the copies' words; **neither was compared with the publisher's page**, and that comparison is owed.

| Source | Read in | Licence of the text |
|---|---|---|
| **ZR**: New York City Zoning Resolution, Department of City Planning, the sections named, each with its date of last amendment | `plloppii/nyc-zr` at `43a76379`, one file a section, from zr.planning.nyc.gov | the City's; the copy's MIT licence leaves the text out by name. Numbers only are taken |
| **BC**: New York City Building Code 2022, chapters 10 and 30, and **MDL**: the state's Multiple Dwelling Law, section 30 | the same copy, from the Buildings Department's PDFs | not stated in the copy. Numbers only are taken |
| **ADB**: Approved Document B (fire safety) volume 1, dwellings, in *The Merged Approved Documents*, October 2024, for England | `priscilla254/RAG-Construction-Assistant` at `59d6ded2`, text extracted from the PDF by clause | Open Government Licence, as the document says of itself |

The first is a zoning law and the second a building law of one dense city, and the third is guidance for one country. They bound what may be built there; they are not a survey of what is. The zoning clauses are for the part of a building above a base, in named districts, and the plate here is held to them from the ground up.

## What was taken

Feet are converted at 0.3048 m, and a limit taken from a source is rounded to its strict side. The stairs' separation is the building rules' own figure and not a source's rounded: its row says how the two stand.

| What | The source's words, in short | Here |
|---|---|---|
| Plate area | a residential tower storey at most 10,000 sq ft: ZR 62-343(d)(2)(i) (2024-12-05), 117-344(a) (2025-11-12); any tower storey the same: 87-323(c) (2024-12-05); others read allow 8,500 (131-434) to 12,000 (93-566) | at most 929.0 m². **Not taken:** the same clause of 62-343 holds a third of the height of a tower near its district's greatest height to 8,500 sq ft; the floors here repeat, and no storey is smaller than the one under it |
| Sides | at most 100 ft facing a shoreline; where it faces two, 130 ft along the other frontages: ZR 62-343(d)(1) | the longer at most 1.3 of the shorter, the ratio of those two lengths. **The clause gives lengths; the ratio is this page's arithmetic.** Other districts allow a longer plate (100 by 170 ft in 125-34), which is a slab's proportion |
| Coverage | a tower covers at most 65 % of its lot to 300 ft and 50 % above: ZR 23-435 (2024-12-05) | the same, beside the district's own coverage; a plate over half its lot stops at 91.4 m |
| Clear of the side lines | 40 ft between two buildings on one zoning lot below 125 ft, and 80 ft above it unless the high parts cover little of the lot: ZR 23-371(c)(2); 50 ft between two towers on one lot: ZR 87-323(a) | 6.1 m each side, so two point towers on neighbouring lots stand 40 ft apart. **The rules are for one lot, and only the 40 ft is taken. Every tower of the pinned town is over 125 ft (its lowest, 15 floors, is 49 m), so on one lot the 80 ft half is the one that would apply to it** |
| Two stairs | two exits a storey for up to 500 occupants, one only in small buildings of few storeys: BC 1006.3.1; more than one common stair past 11 m or three storeys: ADB 3.28, 3.59 | two, always |
| How far apart | half the plan's diagonal, or a third with sprinklers: BC 1007.1.1 and its exception 2, measured between the centres of the stairs' doorways: 1007.1.1.1 | the building rules' own 0.33 of the diagonal between the stairs' centres, which is a hair **under** a third (0.330 on some towers). Between the doorways, as the clause measures, they are at least a third on every tower of the pinned town, which a case holds; the nearest pair is 0.39. So the sprinklered case, not the half |
| Walk to a stair | from a flat's entrance door, "30m max." along a corridor without dead ends and "7.5m max." in a dead end: ADB Diagram 3.8, which 3.27 sends to. 3.27 also names Table 3.1, **whose rows are missing from the copy read**, so nothing is taken from it. BC Table 1017.2 is looser (150 ft, 200 with sprinklers) | 30 m, to **both** stairs. The corridor is a ring, so no door is in a dead end |
| Stair | risers at most 7 in, treads at least 11 in, 44 in wide, landings as deep: BC 1011.2, 1011.5.2, 1011.6 | two flights between storeys, so 4.8 m of core at a 3.2 m floor |
| Cars | an elevator from five storeys: BC 3002.4; at most four in a hoistway, two hoistways from four cars: BC 3002.2 | two hoistways of at most four, and never fewer than two cars |
| Dwelling depth | in an apartment of three rooms or fewer, no room more than 30 ft deep from the street or yard it faces: MDL 30(3) | at most 8.8 m (28.9 ft), the building rules' own `unit_depth_max` |

BC 1020.2's 44 in is the narrowest corridor; the building rules' 1.8 m is wider and was kept.

## What no readable source gave

No bound is claimed for these, and no figure is quoted. The case prints what the generator makes, and the numbers are on [the city's page](../subsystems/city.md#the-point-tower).

- **The core's share of a floor.** Papers on space efficiency in tall residential buildings were found by title and could not be opened.
- **Dwellings a core or a floor.** City design guides were found and could not be opened.
- **Slenderness**, height over the shorter side.
- **The number of floors.** At least 8 and at most 60, chosen here.
- **Which lots are a slab's.** A lot whose street side holds a slab of the slab's full length goes to the slab, chosen here.
- **The plan's arrangement.** Two dwellings across the front and two across the back, and a ground-floor lobby two of the rules' modules wide, chosen here.
- **Cars against height and population.** The count is the building rules' one per 60 dwellings above the ground, with the floor of two chosen here so that one can be out of service.

Owed, to be opened where the network allows (citation details unchecked): Toronto's *Tall Building Design Guidelines*, Vancouver's bulletin on residential tower floor plates, Dublin's apartment guidelines on dwellings a core, and a space-efficiency study of residential towers. Each might tighten a row above or fill one of the four.

## What followed for the design

- **The stairs set the core's size, not the cars.** Two stairs a third of the diagonal apart inside a core only two stairs deep means opposite corners, and the core as long as the distance needs. A deeper dwelling lengthens the diagonal and so the core.
- **The area limit sets the dwellings' depth.** The corridor and the core take what they take, so at 929 m² the dwellings are nearer the 6.4 m end of the rules' range than the 8.8 m one.
- **A plate is a function of the lot**, with no draw in it: the deepest dwellings whose plate the lot, the area, the coverage and the ratio all allow. So the plan can ask whether a lot takes a tower with the same function that lays one out.
