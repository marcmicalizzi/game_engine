# The shell of a vernacular house: the numbers, and where they come from

Status: grounding for [structures](../subsystems/structures.md) (roadmap G65), 2026-11-14. This
page is the **shell's**: wall thickness and span by material, storey heights, door and window
sizes, roof pitch and depth by covering. The interiors' numbers (plan types, room sizes, stairs,
hearths) and the village's (plots, lanes) have pages of their own. It says what each number is,
its range, its source, how far the source was read, and which numbers have **no source yet** and
stand as stated guesses.

The description itself carries no default a source would argue with: every number below is a
field of `engine.structure.Description` that a filler or an author sets. What this page grounds
is the **example cot** (`structures::example_cot`), the validator's ranges, and the mesher's own
constants (a frame's section, a lintel's bearing).

## Sources, and how far each was read

| # | Source | Read |
|---|---|---|
| 1 | Thatching Info, "A Beginner's Guide" (thatchinginfo.com), a working thatcher's reference site | The page, whole, through a fetch that returned its numbered statements; quoted below |
| 2 | Building Conservation Directory, "Thatched Roofs: An Introduction" (buildingconservation.com, 1995) | The page, whole; it gives lifespans and ridge intervals and **no** pitch or depth |
| 3 | New Forest National Park Authority, "Chalk and clay cob" (historic buildings guidance leaflet) | First its search summary only; the leaflet itself (NPA 00140, December 2013) whole, as the PDF's text, on 2026-12-24, no copyright notice found in it. It gives the lifts, the thickness at the plate and the overhang, and **neither a thickness at the foot nor a plinth's height**, both of which the summary had put to it |
| 4 | Designing Buildings Wiki, "Cruck frame" | The page, whole |
| 5 | Building Conservation Directory, "Early Timber Doors" | The page, whole; it gives plank thickness only |
| 6 | East Dorset District Council, "Cob Walls in East Dorset" (planning guidance) | Search summary only: its host, the county council's, refused the fetch (403, 2026-12-24) |
| 7 | A builders' forum thread on an old rubble cottage (walls about 500 mm, bedroom ceilings "barely 2 metres") | Its first post, 2026-12-24 (BuildHub, 11 December 2021; © BuildHub Forum Management Limited): one anecdote, used as a sanity check and nothing more. The poster calls the wall cob and describes it as mostly stone and rubble in lime mortar |
| 8 | G. A. T. Middleton, *Modern Buildings* vol. 2, "Doors and Framings" part 2 (chestofbooks.com), a textbook of about 1900 | Its ledged-door section, whole (second reading, below) |
| 9 | New Forest NPA, "Chalk and clay cob", the web page of source 3 | The page, whole (second reading): it replaces 3's summary |
| 10 | Building Conservation Directory, "Earth Buildings and Their Repair" | The page, whole (second reading) |
| 11 | Thatching Info, "Laying Standard Thatch Coatwork" | The page, whole (second reading) |
| 12 | Thatching Info, "Ridging a Thatched Roof" | The page, whole (second reading) |
| 13 | Building Conservation Directory, "Thatching with 'Long Straw'" | The page, whole (second reading) |
| 14 | Thatch Advice Centre, "Eaves" | The page, whole (second reading) |
| 15 | *Notes on Building Construction*, "Rubble, General Remarks" (chestofbooks.com) | The page, whole; one sentence cut by its scan |
| 16 | Historic Scotland, *Stone Floors*, an INFORM guide (R. Curtis, March 2010) | Whole, as the PDF's text, 2026-12-24, from the publications host of the body that succeeded it; no copyright notice found in it |
| 17 | West Suffolk's council, *Colours and Finishes for Historic Buildings* (November 2007); Babergh and Mid Suffolk councils, *Limewash and Paints* (3rd edition, October 2025) | Their passages on limewash, pigment and tar, in the PDFs' text, 2026-12-24; no copyright notice found in either |
| 18 | Thatch Advice Centre, its maintenance page and its column of May 2017 | Both pages, 2026-12-24 (© Thatch Advice Centre) |
| 19 | Babergh and Mid Suffolk councils' guide to works to windows (3rd edition, October 2025); Cotswold District Council, "Traditional Casement Windows" (November 2013); a joinery federation's glazing factsheet | The first's section on mullions and the second whole, in the PDFs' text, 2026-12-24, no copyright notice found in either. The factsheet: **a search snippet only** (its host answered with a server error) |
| 20 | *American Standard Building Code Requirements for Masonry*, A41.1-1953 (National Bureau of Standards Miscellaneous Publication 211, 1954) | Section 6.2 in the scan's text, 2026-12-24, from the bureau's own host; no copyright notice found in it |
| 21 | P. Baker, *In situ U-value measurements in traditional buildings*, Historic Scotland Technical Paper 2 (October 2008) | Its list of buildings and its table of results in the PDF's text, 2026-12-24 (Crown copyright) |

**The second reading** (rows 8 to 19, and 5 and 6 again; the night of 2026-11-14) was made by a
research sub-agent through a fetch that returns a summariser's account of a page and not its
text. Every number taken from it below is a close paraphrase, none a quotation, and should be
checked against its page before it is pinned harder than it is here. What that reading looked
for and **did not find** is listed under each table, because a missing number is a choice the
mesher made and not a fact.

**The third reading** (2026-12-24, roadmap T452) opened what the first two had only as a search's
excerpt: rows 3, 7 and 16 to 19 above, with rows 20 and 21 found that day for the rubble wall. A web
page was read through the same fetch, a PDF by its extracted text. No number the code holds was
changed by it.

Not reached tonight, and what the page would want from them: R. W. Brunskill, *Illustrated
Handbook of Vernacular Architecture* (wall materials by region, plan and section dimensions) and
*Houses and Cottages of Britain*; M. W. Barley, *The English Farmhouse and Cottage*; the Devon
Earth Building Association's leaflets on cob. They are books and leaflets not online in a form a
fetch reads.

## Roof pitch and depth by covering

| Number | Value used | Range | Source |
|---|---|---|---|
| Thatch, least pitch | | 45° | 1: "a roof structure, with a minimum pitch of 45 degrees, is necessary for a successful thatched roof" |
| Thatch, wanted pitch | 50° (`pitch` 1192 permille) | 50° to 55° | 1: "50 to 55 degrees of pitch is more desirable" |
| Thatch, the coat's depth | 30 cm (`thickness`) | 22.5 to 37.5 cm | 1: "an overall thickness of anything between 9 and 15 inches (225/375mm)"; combed wheat reed at the low end |
| A thatch course | (not modelled) | about 15 cm | 1: "courses of thatch are usually around 6 inches (150mm) thick" |
| Eaves overhang over an earth wall | 35 cm (`overhang`): **under the range**, traded for the door (below) | 40 to 70 cm | 3: a cob wall wants a roof overhang of 400 to 700 mm; a thatching reference in the same search (summary) has straw eaves bundles overhang the wall by 300 to 375 mm, so a stone wall takes less |
| Verge overhang | 25 cm (`verge`) | | **no source**: a guess at about half the eaves' |
| Slate, stone slate, pantile pitch | (no example yet) | | **no source read**; a row for the filler's grounding |

`pitch` is rise over run in permille so that no decision takes a tangent: 45° is 1000, 50° is
1192 (tan 50° = 1.1918), 55° is 1428. The mesher lights a covering of 15 cm or more as soft,
which every thatch in the range above is and no slate is.

## Walls

| Number | Value used | Range | Source |
|---|---|---|---|
| Cob wall thickness | 60 cm (`example_cot`'s `wall`) | about 60 cm at the foot, tapering, perhaps 30 cm at the wall plate | 10: about 600 mm. 3: the wall thins as it rises and may be no more than 300 mm at the plate (the first search's summary had also given it the 600 mm, which its text does not hold; 6 did not open); the taper is **not modelled**: a wall is one thickness |
| Rubble stone wall thickness | (the tests' 50 cm) | 35 to 60 cm on the traditional walls measured; 41 cm (16 in) at least in one code | 21: walls with a rubble face of 350, 400 and 600 mm among the Scottish buildings it lists, its one cottage 400 mm. 20, section 6.2.2: a rubble wall 4 in thicker than other masonry and never under 16 in, a modern American rule. 7: about 500 mm, one house. The 30 to 61 cm that stood here was a masonry reference's, seen only in a search's summary and not found again |
| Plinth under cob | 30 cm above the floor (`plinth_top`) | 15 to 120 cm above the ground | 10: footing walls of brick or rubble 150 to 1,200 mm high. 3: a plinth of stone or brick, no height given, and many New Forest cob buildings have none. **The 300 to 450 mm the first summary gave is in no source opened** (looked for again, 2026-12-24): the value stands on 10 alone |
| Cob lift | (not modelled) | up to 60 cm | 3 |
| Bay | 6 m room (one long bay and a bit) | 3.6 to 4.8 m between cruck pairs; a small cottage one bay or two | 4: "spaced somewhere between 12ft (3.6m) and 16ft (4.8m) apart to form bays – a typical small cottage might comprise just one, or possibly two bays" |
| Span (the house's depth) | 4 m inside | | 4 gives a cruck blade "typically 5m-long", which at fifty degrees spans about 6.4 m between feet at most; a recorded cruck house in the same search is about 16 ft 6 in (5.0 m) deep (summary; the snippet was fragmentary). 4 m inside 60 cm walls is 5.2 m over the walls |

The example's 6 m by 4 m room is therefore at the generous end of a one-room cot: the filler's
grounding should bring a distribution, and one bay of 4.5 m is the commoner size.

## Storeys, doors and windows

| Number | Value used | Range | Source |
|---|---|---|---|
| Floor to wall plate, one storey | 240 cm | | 7 (one anecdote): upper ceilings of barely 2 metres. **No survey read.** The number is set by the walker, not a source: an eave's edge hangs `pitch x overhang` under the plate (at fifty degrees, 54 cm for a 45 cm overhang), the first cot's plate at 210 cm put its eave at 1.56 m across a 1.9 m door, and the walker is 1.8 m. 240 cm with a 35 cm overhang puts the edge at 1.98 m. A real cot solves it otherwise (a lower door, an eave lifted over it, a deeper plinth), which the description can say and the example does not |
| Door, clear | 90 by 190 cm | | **no source**: 5 gives only the planks ("generally 25-32mm thick", two to four planks a door). The width is the walker's: plan 14 §14.4 wants 80 cm clear with the leaf open. A historic cottage door is commonly lower than 190; the walker's capsule is 180 |
| Window, clear | 80 to 90 wide, 85 tall, sill at 95 | | **no source**: small because early glass was (19, the casement guide: until larger sheets were made, small panes had to be joined in lead or by glazing bars, and a casement was usually no wider than about 450 mm) |
| Frame sections | door 60 by 100 mm, window 50 by 70 mm, glazing bars 30 mm | | **no source**: joinery practice as remembered, not read |
| Lintel | 140 mm deep, bearing 150 mm each side | | **no source** |
| Threshold | 20 mm | | the mesher's, to keep the reveal's foot out of the floor's plane; under the walker's 0.35 m step |

## A thatch's courses, eave and ridge

| Number | Value used (the example cot) | Range | Source |
|---|---|---|---|
| Courses up a slope | 30 cm apart (`course`): 12 on the cot's 3.5 m of slope between the cut eave and the ridge course | fixings 300 mm apart up the roof; most roofs have 10 to 20 courses; a course about 150 mm thick (combed wheat reed about 100) | 11 |
| A course's step | 12 mm (`course_step_mm`) | | **not found**: a dressed coat is close to one plane, and no source read gives how far a course's butts stand. A choice, small: the first picture, at 25 mm, read as weatherboard |
| The coat's depth | 30 cm (`thickness`) | 225 to 375 mm; long straw at least 350 new | 11, 13 |
| The eave's cut | square to the slope (`eave_cut`) | cut with an eaves knife; the front edge straight and level; a water reed eave one coat thick and very even, a straw eave on an old roof thicker | 13, 14. The cut's **angle is not found**: square to the slope is the plane of the stems' butts, and is chosen |
| Eave overhang by material | (the roof's `overhang`) | long straw 375 to 450 mm, combed wheat reed 300 to 375, water reed 375 to 450 | 11 |
| The ridge | a block, 6 to 8 cm proud over the last 45 cm of slope | a block ridge cut straight, 75 to 100 mm thick; a wrap-over ridge 100 to 150 mm over its roll; a butts-up ridge covers about 900 mm down each side | 12, 13. The 45 cm skirt is **a choice** between them |
| Ridge renewed | (see "Tint and age") | every 8 to 12 years | 13 |
| Not modelled | | the brow course (about half a course thick); liggers on a long straw roof's eaves and barges, sparred about every 100 mm; a patterned ridge; netting | 11, 12, 13 |

## Tint and age

What the generated variants `plaster/lime_*` and `thatch/straw_*` stand on
([structures](../subsystems/structures.md#variety-a-description-states)). Their colours are
linear albedos **chosen by eye against the words below**: no source read gives a measured colour.

| Number | Value used | Range | Source |
|---|---|---|---|
| Limewash pigments | white, cream, ochre, pink | red ochre giving pink and yellow ochre pale yellow, the two tints most associated with Suffolk; a palette from pale pink through terracotta to yellow, and white and off-white | 17, West Suffolk's, which finds little evidence of coloured outsides before the 18th century, has painters of the 17th to the early 19th show white and off-white houses, and dates the pigmented washes to the late 19th. Babergh and Mid Suffolk's: the evidence is limited, with some for "Suffolk pink", and the old pigments gave pastel or earth tones. Neither names cream as such |
| Where walls are plain | the base and `_white` | East Dorset cob is off-white over a sand-and-hair render, and coloured walls are not characteristic there | 6 (snippet: its host refused, 2026-12-24) |
| A dark plinth | (not modelled) | East Dorset plinths are often rendered and painted black; tar became popular in the Victorian period, on timber framing, weatherboarded barns and daub. **No band height found** | the plinths 6 (snippet); the tar 17, Babergh and Mid Suffolk's, which does not speak of plinths |
| How long a coat stays gold | `_new`: its first year or two | looks new for one to two years, then charcoal grey; "silvered down" from bright yellow after 15 to 18 months | 18: the first figure its maintenance page's, the second its column's |
| A ridge's age against its coat's | (one role a roof) | a ridge is replaced every 8 to 12 years, so it is usually newer than the coat under it | 13 |
| The mix within one village | the filler's | | **not found**: only the regional statements above |

## A cob wall's shape

| Number | Value used (the example cot) | Range | Source |
|---|---|---|---|
| Thickness at the foot | 60 cm | about 600 mm | 10 |
| Thickness at the plate | 52 cm (`top_thickness`) | "diminishes with height", perhaps no more than 300 mm at the wall plate | 9. The cot's wall is 2.1 m of cob, not two storeys of it, so it is taken an eighth of the way and not to 300: **a choice inside the source's range**. The first pictures had 45 cm, which read as a tent: 15 cm in 2.1 m is more lean than a cottage shows |
| Which face leans | the outer | | **not found**: no source read gives a batter as a ratio or says which face; the outer is the common account and is chosen |
| Plinth height | 30 cm (`plinth_top`) | footings of brick or rubble 150 to 1,200 mm high | 10. A pamphlet's 300 to 450 mm above ground was a search snippet and was not found again (2026-12-24): nothing rests on it |
| Plinth proud of the cob | 4 cm (`plinth_proud`) | | **not found**: whether a plinth stands proud of, flush with or behind the face, and by how much. A choice |
| Corners | rounded to 12 cm (`arris`) | "gently rounded rather than sharp"; no radius | 6 (snippet: its host refused, 2026-12-24). The radius is **a choice** |
| The face's wander | 12 mm (`wave`) | | **not found**: no source measures it. A choice, small enough to be a render over lifts and large enough to light |
| Lifts | (not modelled) | usually no more than 600 mm, visible on unrendered walls | 9 |
| Render | (the material's) | coats of 8 to 10 mm, three for about 20 mm | trade guides, snippets only |
| Roof overhang over cob | (the roof's `overhang`) | 400 to 700 mm | 3 and 9 |

## Laid work

What the generated sets `stone/flag` and `stone/rubble` are drawn to
([matgen](../subsystems/matgen.md#masonry)).

| Number | Value used | Range | Source |
|---|---|---|---|
| A flag floor's rows | 35 to 60 cm wide | laid in lines, the next row a little wider or narrower, which used up what the quarry sent; no width given | 16. The two widths are **a choice** |
| A flag's width | (the row's) | up to 600 mm | a period-homes magazine, **snippet only**: the host of its article refused (403, 2026-12-24), and its publisher's other article on old stone floors gives no size. 16 gives none either |
| A flag's length | 45 to 90 cm | | **not found** in a source that opened: a choice |
| A flag floor's joints | 8 mm, 4 mm down | about 3 to 5 mm, and up to 5 to 17 mm on early floors; pointed with lime mortar in every case, fine sand added in the wider ones | 16. 8 mm is an early floor's, inside its 5 to 17, chosen so a joint is four texels. The depth is **a choice**, and so is the trodden earth: 16 has no joint left open |
| A flag's thickness | (not drawn) | 40 mm to over 150 mm | a lime supplier's knowledge base, snippet only |
| Coursed rubble's courses | 10 to 20 cm | regular coursed rubble: 4 to 8 in; random rubble built in courses is levelled every 12 to 14 in, two or three stones deep | 15 |
| A rubble stone's length | 15 to 40 cm | | **not found**: a choice |
| A rubble wall's joints | 18 mm, 9 mm down | | **not found**: a choice |

## Leaves, shutters and unglazed windows

| Number | Value used | Range | Source |
|---|---|---|---|
| Boards to a door's leaf | 4 on a 90 cm opening (a board about 19 cm) | two or three upright planks on the earliest doors, four common from the seventeenth century, their widths unequal | 5 |
| A board's thickness | 3 cm | 25 to 32 mm | 5; 8 has 3/4 to 1 1/4 in |
| Ledges | 3 to a door | three or four | 5, 8 |
| Braces | none | ledged-and-braced doors date from the middle of the nineteenth century: a cottage door before 1800 is ledged only | 5 |
| Hinges and latch | **not drawn** (no iron surface) | wrought-iron straps, the early ones a loop on a pintle; tee hinges opposite the ledges; a thumb latch | 5, 8 |
| An unglazed window | mullions and shutters | a timber-framed house's windows in Suffolk were at first unglazed, their mullions built into the frame, closed by hinged or sliding shutters | 19, the Suffolk guide |
| A mullion's setting | on the cant | sometimes square, most often set on the cant (a "diamond" mullion) | 19, the Suffolk guide |
| A glazed light's width | (not used: no glass) | usually no wider than about 450 mm (18 in) a casement; glazing bars 13 to 19 mm | the width 19, the Cotswold guide; the bars **a snippet**, not in either guide's text (2026-12-24) |

**Not found, so chosen**: a historic leaf's width and height (the opening's, less its frame); a
ledge's section (2.5 by 15 cm) and where the ledges sit (20 cm from the head and the foot, one
between); a mullion's section (4.5 cm) and spacing (the description's count; the cot's are 16 to
17.5 cm apart); a shutter's boards (2 cm, two ledges 2 by 9 cm) and how it is hung (as a door's
leaf, inside, folding back into the reveal); which way a cottage door opens (inward here).

## What this leaves open

- The door, window, storey-height and joinery numbers stand without a source. They are fields or
  named constants, so a read of Brunskill or a county survey changes numbers, not shapes.
- What the second reading looked for and did not find stands as choices, each named under its
  table: a batter's ratio and which face leans, a corner's radius, a plinth's projection, a
  face's wander, a course's step, an eave's cut angle, a leaf's and a mullion's sections, a
  flag's length, a rubble wall's joint, and every colour.
- Not modelled: a cob wall's lifts, a rounded reveal, a thatch's brow course, liggers and
  patterned ridge, a tarred plinth, ironwork, glass.
- Pitch and depth for slate, stone slate and tile want the same table before a filler offers
  them.
