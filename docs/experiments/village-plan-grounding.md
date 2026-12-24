# The plan of a village: grounding (G69)

Recorded 2026-11-14 for the village filler ([village](../subsystems/village.md), roadmap G69, plan
[14 §14.3](../plan/14-structures.md#the-village-filler)). The owner's rule
(`AGENTS.md`, "Anything that represents the real world is grounded in its research first"): what is
known about how a rural village is laid out, found and read before the filler was designed, with
each number the filler pins, where it came from, and **how far the source was read**. The houses'
own dimensions (walls, storeys, rooms, stairs) are the other two legs' pages; this page is the
plan: plots, lanes, how a house stands to its lane, and how many houses make what.

**What kind of reading this was.** One evening's search by a research agent with a page fetcher
that returns a digest of most HTML pages; three sources were read as their own text (Roberts 1982,
the Burford panel, parts of two survey reports), the rest are digests, abstracts or search
snippets and are marked so. Historic England's *Medieval Settlements* guide, the obvious first
source, refused the fetcher (HTTP 403) and was **not read**. **No opened source gives a measured
village toft frontage**: the frontage below rests on town burgage plots and on the unit planned
villages were laid out in, and is marked as an inference.
Nothing here is a fit to a survey; where the page says "a choice", it is one. Every figure below
is restated from its source, not quoted.

**Read again on 2026-12-24** (roadmap T452): Sheppard's article (S), known until then by its abstract,
was read whole, and it gives what this page had said no source gave: **the measured breadths of
seventy village streets and greens, and the depths of their rows**. They are wider and deeper than
the filler's defaults, which are unchanged; the rows for the street and the depth say by how much.
Sources P and K were opened the same day.

## Sources

| # | Source | Read |
|---|---|---|
| R | B. K. Roberts, *Rural Settlement: An Historical Perspective*, Historical Geography Research Series 9 (1982), hgrg.org.uk | the whole text extracted; the sections on classification, thresholds and origins closely |
| B | Victoria County History, *Burford* explore panel 2 (one page, PDF) | whole |
| S | J. Sheppard, "Metrological analysis of regular village plans in Yorkshire", *Agricultural History Review* 22 (1974) 118-135 | the whole article, 2026-12-24, in the scan's text from the British Agricultural History Society's own site (© the society, all rights reserved); its figures are drawings and were not read, only what the text says of them |
| A | Alnwick Civic Society, "Rods, poles and perches" | a digest of the whole page |
| D | Designing Buildings, "The history of the dimensions of roads" (citing the *Leges Henrici Primi*, c. 1114-18, and the Statute of Winchester, 1285) | a digest of the whole page |
| I | gov.uk Rights of Way Advice Note 11 (withdrawn), on inclosure awards (Inclosure Consolidation Act 1801 s. VIII; the Glatton award, 1820) | a digest of the page |
| W | A summary of J. G. Hurst's description of Wharram Percy's houses (a university course page), and an excerpt at medievalists.net | digests |
| G | English Heritage, Gainsthorpe medieval village, history page | a digest of one page |
| H | University of Hull, deserted medieval villages project page (the Medieval Settlement Research Group's and R. Jones's thresholds) | one section |
| Y | Brigantia Archaeological Practice, *Yoden* village report (2004) | text extracted and searched, not read whole |
| P | J. Blair, "Grid-planning in Anglo-Saxon settlements: the short perch and the four-perch module", *Anglo-Saxon Studies in Archaeology and History* 18 (2013) | its account of the perches, 2026-12-24, in the PDF's text from the University of Exeter's host (© Oxford University School of Archaeology and the authors) |
| K | A. Gaunt, topographic survey NCA-004 of West Burton, for Nottinghamshire County Council | its description of the village street, 2026-12-24, in the PDF's text from the council's host; no notice found for the report itself |

## Plan forms

Roberts (R) classifies a village's plan by three attributes: its **shape** (rows, or an
agglomeration), its **regularity** (regular or irregular; a regular agglomeration is a grid or a
radial plan) and whether it has a **green**, giving about ten basic families, with multiple-row
and composite (polyfocal) plans built from them. Row plans dominate northern England, among them
the regular **two-row** village whose rows face each other across a street or a green; composite
plans are commoner in the Midlands and the south. Regular plans are dated to about the 1080s to
1130s and on into the thirteenth century. A row is a run of **tofts** (the house plots), each
house with its toft behind it, running back to a **back lane** or the field's edge (R; the Yoden
report (Y) says the same of a Durham two-row green village; an excavation report on Laxton has
its tofts and crofts running from the two main streets back to back lanes, text extracted).
Roberts himself asks what separates an unsurfaced street from a green, which is why this filler
has one street form with a width: a green is a wide street.

**What the filler builds of this**: the **row plan**, regular, one row or two, along a lane the
author draws (a polyline), the two rows facing across it; a second lane makes a second street. An
agglomeration, a radial or grid plan, a green with a pond, a church at the head of the street and
back lanes are **not built** ([village](../subsystems/village.md#not-yet)). Of the church S says that in
regular Yorkshire villages it and the manor house often stand at the ends of the rows or apart from
them; nothing opened here says where a well stands. Neither is placed.

## Numbers

| What | Value the filler uses | From | Standing |
|---|---|---|---|
| The unit of layout | the **perch**, 5.03 m (16.5 ft), a parameter (`perch_m`) | A: the statute perch, 5.5 yards. S: from a sample of a hundred regular Yorkshire villages, the 18 ft perch (5.49 m) was the most used in laying them out and a 20 ft one in a minority; the statute perch had been fixed by 1305, and local ones stayed longer than it. P: a short perch of about 15 ft (4.6 m) in Anglo-Saxon planning nearly everywhere but Wessex, out of use after about 1000. | The statute value is the default; the sources disagree on the unit (15, 16.5, 18, 20 ft), which is why it is a parameter and why the range 4.5 to 6.1 m is accepted. |
| A plot's frontage on the street | **2 to 4 perches** by seed (10 to 20 m at the statute perch), whole perches | B (a town, not a village): early Burford plots a perch and a half wide, later twelfth-century ones three perches (7.5 and 15 m). Cricklade plots mostly 2 perches (about 10 m; **snippet**: the survey's host refused, 403, and the excavation report's pages opened on 2026-12-24 give poles for the defences and the streets and none for a plot). A: Alnwick plots about 28 ft (8.5 m) wide by Conzen's survey. | **Inference.** No opened source measures a village toft's frontage: S measures whole rows, which in 68 of the 182 villages it tests come to 2 perches of 18 ft for each bovate the village was assessed at, and in 21 more to one: a tax's unit and not a plot's. The range is the towns' 1.5 to 3 perches moved up by half a perch because a rural house stands long side to the street here (below) and needs its own length of frontage; a frontage narrower than a house's length plus its side gaps turns the house gable-on. |
| A plot's depth (the toft) | **8 perches** (40 m) by default, 2 to 30 accepted | R: Durham row plans have short rectangular tofts under 150 m from the street frontage; west Durham's long tofts are often about 200 m, Cumberland's over 300 m. B: Burford 14 to 28 perches (76 to 140 m). G: Gainsthorpe's paddocks about a quarter acre (0.1 ha). S, toft and croft together: of 84 rows under about 254 m deep, 54 lie between 61 and 122 m, with the commonest depths at 8, 12, 16 and 20 perches of 18 ft (44, 66, 88 and 110 m). | Within the sources' range at its short end, **a little under the shallowest of S's common depths and well under most of its rows**: 3 by 8 perches is 0.06 ha, a little under Gainsthorpe's quarter acre. A choice for a test scene's size; the range accepted reaches Roberts's 150 m. |
| The street between two facing rows | **6.1 m** (20 ft) between the plots' fronts | D: the *Leges Henrici Primi* asks of a highway that two wagons can pass (about 20 ft). I: the Glatton award's private roads are twenty feet broad; the 1801 Act's public carriage roads 30 ft or more. | A highway's and an award's figure used for a village street, and **narrower than the measured ones**: S has seventy streets and greens of regular villages, 64 of them under 49 m, the commonest breadths 2, 4, 6 and 8 perches of 18 ft (11, 22, 33 and 44 m), so the narrowest of those is nearly twice the default and the widest is over the 40 m accepted. K: West Burton's hollow way is 12 m between its tops and 4 m along its floor at the shallow end, 20 m and 6 m where it is deepest. High Worsall's up to 40 m is a **snippet** (its report's host refused, 403). The default is unchanged: it is the way two wagons need, where S measures front to front, and the width is a parameter. |
| The worn tread in the street | **3 m**, a parameter | none | **A choice**: one cart and a person beside it. No cart gauge was found in an opened source. The tread is what is benched and kept bare; the rest of the street is verge. |
| How a house stands | long side to the street, its door in that side, when the frontage holds it; otherwise gable-on with the door in the gable | R: each house has its toft behind it; a Herefordshire description of plots with a narrow front on the green and a long yard behind (one section). | **Inference** from the plot's shape; no opened source states orientation. |
| Setback of the house from the plot's front | **2 m**, 0 to 20 accepted | none | **A choice.** |
| Houses | a **hamlet** under 6, a **village** from 6; the scene's is 8 | H: the Medieval Settlement Research Group's minimum for a village is 6 households; Jones (2010) 6 to 60; others propose 15 or 20. R: Northumberland about 1600: a small village 4 to 8 farms, medium 10 to 16, large 20 to 21, the largest 28 to 35, and Roberts calls the thresholds hard to define. W: Wharram Percy about 30 houses in 1368, 16 in 1458. | The class is reported in the plan's summary (`hamlet`, `village`), and the count is the author's. |
| Spacing between neighbours | the plots' frontages, back to back | none | Derived: no source gives it apart from the frontage. |

A house's own size is the house filler's (the rural filler's page). For the plan it matters only
that the peasant houses the sources measure fit the frontages above: Wharram Percy's
thirteenth-century house about 15 ft wide and about twice as long (4.6 by 9 m), its
fourteenth-century longhouse about 20 by 80 ft (W); Gainsthorpe's houses 20 to 30 ft long (G).
A 9 m house long side to the street needs a 2-perch frontage with half a metre to spare each
side, a 12 m one 3 perches.

## The wear and the boundaries

Added 2026-11-15, when the first pictures showed a street as a dark ribbon on a lawn and houses
standing on open grass. **How far this was read: less far than the plan.** One search and two page
fetches; the earthwork survey report that the search's digest quotes (source E below) is a set of
PDFs each over the fetcher's size limit and was **not opened**, and the one page that did open
(an Internet Archaeology gazetteer entry for Wharram Percy) names a boundary bank of the village
and a boundary ditch and gives no material or measure for a toft's edge. So what follows is a
digest's word for the forms and the walls page's sources for the one dimension, and every width of
the wear is a choice.

| # | Source | Read |
|---|---|---|
| E | English Heritage, earthwork survey report of Wharram Percy (Archaeology Data Service, five PDFs) | **a search digest only**: the report itself was not opened |
| T | [dry-stone walls](dry-stone-walls.md), this repository's grounding for the walls capability | its numbers, as that page restates them |

- **What bounds a toft** (E, digest): the survey maps toft boundaries of two phases; the crofts'
  boundaries are **banks**, some **ditched along their outside edges**; one boundary was
  **augmented by a wall** after the manor went, and the surveyors read chalk walling in the
  sharpness of another's sides. R has each house's toft running back to a back lane or the field's
  edge. So: a toft is enclosed, front to back; in earthwork what survives is a bank and often a
  ditch (what stood on the bank, a hedge or a fence, does not survive and no opened source says);
  walls are attested where there is stone.
- **What the plan gives**: the lines (`plot_boundaries`), along the front, the sides and the back,
  a shared side once, a gateway where the path crosses the front. No source opened gives which
  sides were bounded or where a gate stood; all four sides and a gate at the path are **a choice**.
- **What stands on them in the scene**: a dry-stone wall, **1.1 m** to the cope's top, with a
  **1.5 m** gateway. T's range for a field wall is 1.2 m against cattle to 1.6 m against sheep,
  and its module accepts 1.0 to 1.8 m; a wall round a garden keeps stock out and is looked over,
  so the low end, a choice below T's field figures. A wall and not a hedged bank because the
  engine has a wall solver and no hedge; in most of lowland England the commoner boundary is the
  hedge, and this page does not claim otherwise.
- **The wear** (the verge a metre in from the fronts, the worn margin 45 cm each side of the
  tread's edge, the stony middle, a door yard 1.6 m each side of the door): **choices**, from no
  source. They are sized against the plan's own numbers (a 3 m tread in a 6.1 m street leaves
  1.55 m of verge a side) and against the mask level's 25 cm texels, so that each band is at least
  three texels wide and each fade a texel and a half or more.

## Where the budgets and the engine rule instead

- **The ground under a house is a pad** (a `Bench` patch, [tileset](../subsystems/tileset.md)),
  level at the mean of the ground under the footprint's corners and centre. A plot whose footprint
  spans more than `max_pad_step_m` (1.5 m) of ground is left empty and counted, plan 14's rule
  for a lot too steep for its plinth. That number is a choice about earthworks a village would
  not dig, not a source's.
- **A lane is a ground edit and bare ground**, not a mesh: a `Bench` line the tile set writes into
  its heights, whose bands the cover keeps off; its wear is mask regions over that ground (above).
  Its ruts and its camber are not built.
- **Plots are laid out in whole perches from the lane's first point**, in integer millimetres, so
  the same entry gives the same village on every toolchain; a plot never straddles a bend of the
  lane (a gap is left on the inside of a bend), which a real row would have filled with a
  wedge-shaped plot.

## What to read next

Historic England's *Medieval Settlements* introduction (refused the fetcher), the Wharram Percy toft plans (the figure found was
an image), and Roberts's *The Making of the English Village* (1987) for measured plans. A measured
frontage from any of them replaces the inference in the table.
