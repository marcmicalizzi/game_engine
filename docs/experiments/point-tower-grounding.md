# The point tower: what its plate, its core and its stairs are held to (P28)

(2026-12-23, roadmap P28, the first of its four parts. Built behind a switch that is off; run under two compilers and one standard library, Clang 18 and GCC 13 on libstdc++, **not yet on MSVC**.) The city's tall dwelling block was a slab: a corridor with flats on both sides, up to twice as long as it is deep. The other common form is the point tower: a plate near square, the stairs and cars in the middle, flats on all four sides. This page is what could be read about its dimensions, how each source was read, what each clause gives, and what no readable source gave. What the generator does with it is [city](../subsystems/city.md#the-point-tower).

## How the sources were read

Every figure of a regulation here is a fact cited by clause. No text is taken: the middle column of the table below is a summary, and the words of each clause are its publisher's. **Each figure was first read in a copy, and then looked for in the publisher's own publication on 2026-12-23**; the last column says which were found there. A row marked **WAITING** has not been compared, and is not to be relied on until it has.

| Source | The publisher's own text, read 2026-12-23 | Whose text | The terms that site states for it |
|---|---|---|---|
| **ZR**: New York City Zoning Resolution | `zr.planning.nyc.gov`, the page of each section named, with the date of last amendment it gives | the City of New York, Department of City Planning | no licence is stated on the pages read; the site's Disclaimer page, read the same day, disclaims warranties and liability and grants nothing |
| **MDL**: New York State Multiple Dwelling Law, section 30 | `www.nysenate.gov/legislation/laws/MDW/30`, its revision of 2014-09-22 | the State of New York | none on the law's own page. The site's policies page, read the same day, puts its text under Creative Commons BY-NC-ND 3.0 US with added permissions that waive attribution and allow derivative and commercial use, **political fundraising excepted**. The figure is taken as a fact by section, and none of the text |
| **ADB**: Approved Document B, *Fire safety*, volume 1, *Dwellings*, 2019 edition incorporating the 2020, 2022, 2025 and 2026 amendments, with the 2029 changes; for England | the online version (PDF) linked from `www.gov.uk/government/publications/fire-safety-approved-document-b` | Crown copyright 2026 | the Open Government Licence, which the document names without a version; version 3.0 is what was read, at the National Archives on 2026-12-23, after the figures had first been taken from the copy |
| **BC**: New York City Building Code 2022, chapters 10 and 30 | **WAITING, not compared**: `www.nyc.gov` refused the document | the City of New York, Department of Buildings | not known: no page of that site has been read for them |

Contains public sector information licensed under the Open Government Licence v3.0.

That is Approved Document B, above; the licence's text was read on the [National Archives' page for version 3.0](https://www.nationalarchives.gov.uk/doc/open-government-licence/version/3/) on 2026-12-23.

**How each publisher's text was read, 2026-12-23.** Every one was fetched by a command-line client from the publisher's own address, saved to a file, and read from that saved copy as text; the fetches would have followed a redirect, and where the final address was recorded it was the one asked for. None of the addresses in this list refused.

- **ZR**: the page (HTML) of each section named, 62-343, 87-323, 23-435, 23-371, 131-434, 93-566, 117-344 and 125-34, saved and read with its markup taken off. The last two were first answered with a gateway timeout (504), not a refusal, and came when the same request was made again, 117-344 on the third and 125-34 on the fourth; their final addresses were not recorded. The site's Disclaimer page was fetched, saved and read the same way.
- **MDL**: the page (HTML) of section 30, saved and read with its markup taken off, on the first request. The site's policies page the same way.
- **ADB**: the publication's landing page on `www.gov.uk` (HTML), saved on the first request and read with its markup taken off, for the editions it lists and the PDF's address. No figure is from that page. Then the PDF of volume 1, fetched from the government's own publishing host, `assets.publishing.service.gov.uk`, at the address the page named in the table links, saved, and read by text extraction, so its tables were read as extracted text and its drawings were not looked at. Its final address was not recorded.
- **The Open Government Licence**, version 3.0: the National Archives' page (HTML), saved and read with its markup taken off, on the first request.

**BC** is not in the list, because it was refused and stays WAITING.

**Where each was first read.** Two public repositories, from each of which figures were taken by clause and nothing else, then checked against the publisher where the table says so:

- `plloppii/nyc-zr` at `43a76379`: ZR, BC and MDL. Its licence is MIT for its code and **excludes the Zoning Resolution's text** by name; it says nothing of the other two laws' text. By its own account it took ZR from `zr.planning.nyc.gov`, BC from the Department of Buildings' PDFs, and MDL from the `nysenate.gov` text as read through a third site, `newyork.public.law`, whose terms were never read.
- `priscilla254/RAG-Construction-Assistant` at `59d6ded2`: ADB, an extract of the October 2024 edition. MIT by the host's field; its licence file was not read.

Neither is the source of a figure marked compared. **A BC figure has only the first copy behind it so far**, which is why each is marked.

New York's are a zoning law, a housing law and a building code for one dense city, and England's is guidance for one country. They bound what may be built there; they are not a survey of what is. The zoning clauses are for the part of a building above a base, in named districts, and a plate held to them here is held from the ground up.

## Three kinds of number

- **A place's limit** is a field of `engine.city.PointTowerLimits`, and none has a default. The two **named examples** hold them, each from its own place's publications and nothing from the other's.
- **The building rules' own figures** were there before the point tower and stay as they are: `max_travel` 30 m, `stair_separation` 0.33, `unit_depth_max` 8.8 m, `corridor_width` 1.8 m, `elevator_floors` 5, one elevator per 60 dwellings, `two_stair_floors` 4. That 30 m is also England's figure, and the 0.33 near New York's third, makes neither rule either place's.
- **Chosen here**, no source's: the list at the end of [what no readable source gave](#what-no-readable-source-gave), the two stairs a tower always has, and the ratio of 1.3 the first towers were built to, which no example holds.

## What each clause gives

Feet are converted at 0.3048 m. A limit is kept to the centimetre, a stair's to a tenth of a millimetre, and a figure between two units goes to the stricter: a maximum down, a minimum up.

| What | The clause, summarized | The field, and what is done with it | Compared |
|---|---|---|---|
| Plate area | a residential tower storey to 10,000 sq ft: ZR 62-343(d)(2)(i) (last amended 2024-12-05), 117-344 (2025-11-12); any tower storey the same: 87-323(c) (2024-12-05). Elsewhere from 8,500, 131-434(a) (2011-02-02), to 12,000, 93-566(c)(1) (2014-04-29) | `storey_area_max`: 929.0 m² in `new_york_city`. **Not taken:** the same clause of 62-343 holds a third of the height of a tower near its district's greatest height to 8,500 sq ft; the floors here repeat, and no storey is smaller than the one under it | yes |
| Sides | 100 ft on the side that faces a shoreline, and where it faces more than one, 130 ft along the other frontages; 130 ft too where the lot's average depth is under 200 ft: ZR 62-343(d)(1). Elsewhere one side may run to 170 ft: 125-34 (2024-12-05) | `short_side_max` 30.48 m and `long_side_max` 39.62 m in `new_york_city`. The clause limits each side by what it faces; that the shorter side is the one held to 100 ft is a choice made here, and the shallow lot's 130 ft is not taken | yes |
| Coverage | a tower to 65 % of its lot up to 300 ft, and 50 % above: ZR 23-435 (2024-12-05) | `coverage_max`, `tall_coverage_max` and `tall_height` in `new_york_city`, beside the district's own coverage; a plate over half its lot stops at 91.44 m | yes |
| Clear of the side lines | 40 ft between two buildings on one zoning lot below 125 ft, and 80 ft above it unless the high parts cover little of the lot: ZR 23-371(c)(2) (2024-12-05); 50 ft between two towers on one lot: ZR 87-323(a) | `side_clearance`: half of the 40 ft, 6.1 m, in `new_york_city`, so two point towers on neighbouring lots stand 40 ft apart. **The rules are for one lot, and only the 40 ft is taken. Every tower of the pinned town is over 125 ft (its lowest, 15 floors, is 49 m), so on one lot the 80 ft half is the one that would apply to it** | yes |
| Dwelling depth | 30 ft from the street or yard a room faces, in an apartment of three rooms or fewer and in any that is not fireproof, unless the room also has a window on a court: MDL 30(3) (revision of 2014-09-22) | `dwelling_depth_max`: 9.14 m in `new_york_city`. The building rules' own 8.8 m is the tighter | yes |
| Walk to a stair | from a flat's entrance door to a storey exit or a stair lobby, 30 m where escape is in more than one direction and 7.5 m in one: ADB 3.27 and 3.36, Table 3.1 | `travel_max`: 30 m in `england`, held to **both** stairs. The corridor is a ring, so no door is in a dead end | yes |
| Two stairs | in England more than one common stair where the top storey is 18 m up or more, or where the flat does not meet the rules for a single escape route or a small single-stair building, which stops at a top storey 11 m up and three storeys above the ground's: ADB 3.30, 3.32. In New York two exits a storey, one only in small buildings: BC 1006.3.1 | no field: a tower has two, always. That is the plan's arrangement and meets both | ADB yes; **BC WAITING, not compared** |
| How far apart | half the plan's diagonal, or a third with sprinklers, between the stairs' doorways: BC 1007.1.1, its exception 2, 1007.1.1.1 | no field: the building rules' own 0.33 between the stairs' centres, a hair **under** a third (0.330 on some towers). Between the doorways they are at least a third on every tower of the pinned town, which a case holds; the nearest pair is 0.39 | **WAITING, not compared** |
| Stair | risers to 7 in, treads from 11 in, flights 44 in wide and landings as deep: BC 1011.2, 1011.5.2, 1011.6 | `riser_max` 0.1778 m, `tread_min` 0.2794 m and `flight_width` 1.1176 m in `new_york_city`: two flights between storeys, so 4.8 m of core at a 3.2 m floor | **WAITING, not compared** |
| Cars | four in one hoistway at most: BC 3002.2 | `cars_per_hoistway` 4 in `new_york_city` | **WAITING, not compared** |

**What the comparison moved.** No figure in an example and no pin. The clauses for two stairs in England are 3.30 and 3.32 in the current edition, where the 2024 extract had other numbers, and the current one asks for the second stair at 18 m; Table 3.1's rows, missing from the extract, are in the publication and say the 30 m and the 7.5 m. Two New York figures given here before, a corridor's least width and the exit travel distance, were in no field and could not be compared, so they are gone.

## What each example builds

On the default island at seed 2026, with the archetype at the slab's own weight downtown (`point_tower_tests.cpp`; Clang 18 and GCC 13 on one standard library, not yet MSVC):

| Limits | Towers | Plates | Sides to | Floors |
|---|---|---|---|---|
| none picked | refused by name: `riser_max`, `tread_min` and `flight_width` are missing | | | |
| `new_york_city` alone | 11 | 832 to 924 m² | 1.25 : 1 | 15 to 28 |
| `england` alone | refused by name, for the same three: it sizes no stair | | | |
| `england` with a stair of the island's own (0.18 m risers, 0.28 m treads, 1.1 m flights, the test's figures) | 48 | 823 to 996 m² | 1.27 : 1 | 10 to 40 |

Volume 1 of Approved Document B, as far as it was read, sizes no stair, and a core cannot be drawn without one, so England's example needs that much more from the island's own parameters. **The `new_york_city` row rests on the Building Code's stair and cars, which are WAITING.** **The first towers did not depend on a mix**: `new_york_city` alone, beside the building rules' own figures, builds the same 11 towers to the byte.

## What no readable source gave

No bound is claimed for these, and no figure is quoted. The case prints what the generator makes, and the numbers are on [the city's page](../subsystems/city.md#the-point-tower).

- **The core's share of a floor.** Papers on space efficiency in tall residential buildings were found by title and could not be opened.
- **Dwellings a core or a floor.** City design guides were found and could not be opened.
- **Slenderness**, height over the shorter side.
- **The number of floors.** At least 8 and at most 60, chosen here.
- **Which lots are a slab's.** A lot whose street side holds a slab of the slab's full length goes to the slab, chosen here.
- **The plan's arrangement.** Two dwellings across the front and two across the back, and a ground-floor lobby two of the rules' modules wide, chosen here.
- **Cars against height and population.** The count is the building rules' one per 60 dwellings above the ground, with the floor of two chosen here so that one can be out of service.

Owed, to be opened where the network allows (**known from search results only and never opened**, so their citation details are unchecked and no figure of theirs is on this page or in the code): Toronto's *Tall Building Design Guidelines*, Vancouver's bulletin on residential tower floor plates, Dublin's apartment guidelines on dwellings a core, and a space-efficiency study of residential towers. Each might tighten a row above or fill one of the four.

## What followed for the design

- **The stairs set the core's size, not the cars.** Two stairs a third of the diagonal apart inside a core only two stairs deep means opposite corners, and the core as long as the distance needs. A deeper dwelling lengthens the diagonal and so the core.
- **The area limit sets the dwellings' depth.** The corridor and the core take what they take, so at New York's 929 m² the dwellings are nearer the 6.4 m end of the rules' range than the 8.8 m one.
- **A plate is a function of the lot**, with no draw in it: the deepest dwellings whose plate the lot, the area, the coverage and the limits on its sides all allow. So the plan can ask whether a lot takes a tower with the same function that lays one out.
