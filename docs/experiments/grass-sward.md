# Grass sward: research and acceptance (G90)

Reserved on 2026-10-25 for the sward solver: grass as ground coverage, with blade
patches near the eye, clump cards beyond them, and the ground material far away.
This is new work; G75's isolated tufts remain complete and unchanged.

The solver builds on W72's ground masks and W73's streamed placements. Field sway
and caster policies are separately briefed engine work. The owner confirmed on
2026-10-25 that existing cooked paint and distance forms cover the other seams.

The kinds a whole world needs (mown turf first), what this sward lacks against them and the plan
(G235, 2026-11-28) are on [grass-kinds.md](grass-kinds.md).

Research, implementation and acceptance are in progress. Measurements below distinguish
the passing reference patch from the unfinished family. The owner's visual acceptance remains required.

## Dense cover and management states (continuation, 2026-10-25)

The owner prioritizes dense grass to walk through, tall stands, short trodden/mown/grazed cover,
and sparse clumps, with AAA-quality assets and distance representations independently of future
AO, atmosphere and bloom. The continuation changes the unit of construction from an isolated
leaf to a basal shoot with several leaves, then gathers shoots into crowns. Oregon State's
[Bunch and Sod-forming grasses](https://forages.oregonstate.edu/regrowth/how-does-grass-grow/grass-types/bunch-and-sod-forming-grasses)
distinguishes crown-bound tillers from lateral sod growth; its examples include ryegrass and
cocksfoot as bunch grasses and bentgrasses as stoloniferous. Blair, Nippert and Briggs,
[Grassland Ecology (2014), morphology, pp. 398–401](https://www.k-state.edu/ecophyslab/pdf%27s/Grassland%20Ecology_Springer_Reference_series.pdf),
describe shoots as repeated sheath/blade units and explain protected basal growth after defoliation.
These sources justify grouping and clipping, not the authored sample counts or crown radius.

Implementation v5 uses 1–8 rendered leaves per shoot, 1–32 shoots per crown, a 0–1 gathering
parameter and a 0–0.25 m crown radius. Those ranges are authoring controls, not botanical constants.
Alternating leaf directions form a fan around a common root. Boundary correction moves whole crowns, preserving shared roots. Roots stay inside their cells; foliage overhang is included in actual mesh bounds. The near/coarse rungs share every shoot and taper shoulder; the
coarse rung reduces curve tessellation instead of replacing unrelated leaves with wider blades.
Cutting truncates the axis at a horizontal height and keeps the blade's remaining width, rather
than shortening a pointed leaf. Variable cutting height represents uneven grazing; it is an
appearance model, not a grazing ecology simulation. Species dimensions still bound uncut blades.

The dense candidate uses 1024 tall-fescue blades/m², growth range 0.45–1, and an explicit 8500
triangle/m² all-rung cap (5120 near + 3072 coarse + at most 96 cards = 8288). This is a high-quality
candidate, not a new silently enlarged default or a measured frame-budget allowance. The 2400
kind default remains; the low-cost candidate uses 384 blades and two segments (2400 all-rung).
Mown/grazed candidates budget the extra triangles at cut ends explicitly. Rendered leaf area
and projected coverage must be reported separately from biological shoot density.

Persistent walked tracks need runtime state beyond wind: a spatial bend-direction/flattening
field sampled at world roots, stamped by swept contacts, with decay/recovery and tile lifetime
rules. High graphics quality may retain that visual field; low quality must allocate none.
Long-term wear (shorter/sparser grass) is a separate authoring/gameplay mask, not the same as a
recovering bend. Existing sections 35/36 already supply roots, lengths and bend weights; section
41 remains exactly AO/thickness/hue/age. No extra section or CPU object per blade is proposed.
The engine-side field contract needs contact/history support before a persistent-track demo can
be claimed. The current branch's runtime does not implement that history.

The ComfyUI material lab remains available for appearance comparisons. First establish geometric
coverage and management silhouettes; then feed any selected leaf appearance consistently into
near material, cards and ground with provenance. A photographed/generated whole-sward tile must
not be pasted onto each individual blade. No new generated material is claimed in this step.
## Sources and chosen bounds

Leaf dimensions are leaf dimensions, **not culm height**. Growth interpolates within them;
it is an authored growth state, not calendar phenology. Species-specific seasonal colour,
straw fraction and seed production were not established by these sources.

| Quantity | Source and location | Value used | Budget trade |
|---|---|---|---|
| Tall fescue blade | [USFS FEIS, botanical description](https://research.fs.usda.gov/feis/species-reviews/scharu) | 5–70 cm long, 3–13 mm wide | Sample leaves, not whole plants |
| Perennial ryegrass blade | [Kew GrassBase description](https://powo.science.kew.org/taxon/urn:lsid:ipni.org:names:407493-1/general-information) | 3–20 cm, 2–6 mm | GrassBase paragraph; the Flora Zambesiaca width in the same page conflicts |
| Timothy blade | [Kew GrassBase](https://powo.science.kew.org/taxon/urn:lsid:ipni.org:names:415868-1/general-information) | 4–20 cm, 3–9 mm; spiciform panicle | Never use culm height as leaf length |
| Cocksfoot blade | [Kew GrassBase](https://powo.science.kew.org/taxon/urn:lsid:ipni.org:names:397309-1/general-information) | 10–45 cm, 2–14 mm; fascicled panicle | Folded leaf approximated as ribbon |
| Wood melick blade | [Kew GrassBase](https://powo.science.kew.org/taxon/urn:lsid:ipni.org:names:408184-1/general-information) | 5–20 cm, 3–7 mm; open panicle | Woodland profile; density unknown |
| Wavy hairgrass blade | [Kew GrassBase, Avenella flexuosa](https://powo.science.kew.org/taxon/urn:lsid:ipni.org:names:391947-1/general-information) | 5–20 cm, 0.3–0.8 mm; filiform involute | Rolled leaf approximated as ribbon; the old tuft's 4 mm is not this species' width |
| Bent blade | [Flora of China, Agrostis capillaris](https://www.efloras.org/florataxon.aspx?flora_id=2&taxon_id=242301747) | 2–15 cm, 1–4 mm; open panicle | Short growth state, not simulated mowing |
| Red fescue blade | [Kew GrassBase](https://powo.science.kew.org/taxon/urn:lsid:ipni.org:names:30010036-2/general-information) | 3–40 cm, 0.5–1 mm (exceptionally 2 mm) | Common width range |
| Tufted hair-grass blade (G137) | [Kew GrassBase, *Deschampsia cespitosa*](https://static1.kew.org/data/grasses-db/www/imp02819.htm) | 10–60 cm, 2–5 mm; "caespitose; clumped densely", culms 20–200 cm | The tall tussock's profile, `tufted_hairgrass` |
| Mat-grass blade (G137) | [Kew GrassBase, *Nardus stricta*](https://static1.kew.org/data/grasses-db/www/imp06577.htm) | 4–30 cm, 0.5–1 mm, filiform; caespitose, culms 25–60 cm | The short tussock's profile, `mat_grass`; a filiform leaf approximated as a ribbon |
| Growth forms (G137) | Briske and Derner 1998, "Clonal biology of caespitose grasses", in Cheplick (ed.), *Population Biology of Grasses*, Cambridge UP | Caespitose (bunch, tussock) grasses hold their tillers in discrete crowns; rhizomatous and stoloniferous ones spread them as a sod | The two habits as layouts; not read in full here, cited for the classification |
| Forb share (G137) | [Natural England lowland grassland SSSI condition sheet, 2024 draft](https://www.contractsfinder.service.gov.uk/Notice/Attachment/04c2b009-14eb-4859-9e4f-2eee2bf491e7); UKHab's "other neutral grassland" criterion as summarised by a [habitat guide](https://intercom.help/joes-blooms/en/articles/9138437-habitat-type-other-neutral-grassland); [Natural England, MG5](https://publications.naturalengland.org.uk/file/5017566310039552) | Herbs 40–90 % of the sward for a species-rich calcareous grassland (CG2); more than 20 % cover of broadleaved herbs and sedges for "other neutral grassland"; MG5's grasses usually a substantial share, exceptionally 95 % | 0.33 of a hay meadow's cells, 0.1 an improved pasture's: a count of cells standing for cover |
| Field tiller density | [Praat 1995 thesis pp.150–151, PDF 167–168](https://mro.massey.ac.nz/server/api/core/bitstreams/0fbaf226-da07-47c6-9511-ecc60c49fc9e/content) | Ryegrass 5815–7414/m²; tall fescue 3080–3093/m² at 217 days after sowing | Treatment estimates, not universal defaults; other profiles use zero for unknown |
| Grassland LAI | [Scurlock, Asner & Gower 2001, Table 6 p.19](https://info.ornl.gov/sites/publications/Files/Pub57077.pdf), precursor to [Asner et al. 2003](https://doi.org/10.1046/j.1466-822X.2003.00026.x) | Filtered mean 1.71, range 0.29–5.0 | Report mesh one-sided area separately; full 2003 table not retrieved |
| Wind loading | [de Langre 2008 pp.145,159](https://yakari.polytechnique.fr/Django-pub/documents/delangre2008rp-1pp.pdf) | Small-deflection drag scales with speed squared; reconfiguration reduces it | No species EI found; CPU compliance is compatibility, not measured stiffness |
| Canopy frequency | [Py et al. 2006 Table 1 p.430](https://yakari.polytechnique.fr/Django-pub/documents/py2006rp-1pp.pdf) | Wheat 2.50 Hz, alfalfa 1.05 Hz at about 0.68–0.69 m | Neither is a universal grass frequency |
| Coherent gusts | [Finnigan 2000 abstract](https://www.annualreviews.org/content/journals/10.1146/annurev.fluid.32.1.519) | Canopy-scale coherent sweeps | Spatial wind field; full text refused (403, 2026-12-24) |

Watson & Dallwitz's site could not be retrieved. Species-level Kew and Flora of China descriptions
replace it. Praat's field estimates are distinct from controlled-box ryegrass experiments with
much higher tiller counts. Seed-head habits are recorded; reproductive geometry is not yet built.

## Growth forms, the stature rule and the meadow's forbs (G137, 2026-11-08)

The owner (2026-11-08): not all grass is thick and tall — some is clumpy and tall, some short and
thick, some clumpy and thick — and a natural field carries other meadow plants besides grass. The
sources above give the two habits (Briske and Derner 1998): **sod** formers (red fescue, bent,
smooth meadow-grass) spread their tillers by rhizomes and stolons into a continuous turf, and
**caespitose** grasses (tufted hair-grass, mat-grass, cocksfoot, purple moor-grass) hold them in
discrete crowns with ground between. Crossed with stature that is four forms, each a recipe in
[`content/test-scenes/meadow/`](../../content/test-scenes/meadow/README.md):

| Form | Recipe | Profile (blade, source) | Leaves used | Habit as built |
|---|---|---|---|---|
| tall sod | `tall-sod` | red fescue, 3–40 cm × 0.5–1 mm (Kew) | 22–40 cm (`growth_min` 0.55) | 768 blades/m², shoots of 3 in crowns of 4, dispersed (`clumpiness` 0.1) |
| tall tussock | `tall-tussock` | tufted hair-grass, 10–60 cm × 2–5 mm (Kew) | 30–60 cm (`growth_min` 0.4) | crowns 0.5 m apart, 0.12 m radius, a 5 cm raised base; 30 % short turf between (10–17.5 cm) |
| short sod | `short-sod` | bent, 2–15 cm × 1–4 mm (Flora of China) | 4–8.5 cm (`growth` 0.15–0.5) | 1,024 blades/m², two-segment ribbons |
| short tussock | `short-tussock` | mat-grass, 4–30 cm × 0.5–1 mm (Kew) | 12–27 cm (`growth` 0.3–0.9) | crowns 0.25 m apart, 0.05 m radius; 35 % turf between (4–9 cm) |

Every blade is inside its profile's source range (the forms tests hold it); nothing is scaled.
**What is authored and not measured:** the crown spacings (0.5 m and 0.25 m), radii and the 5 cm
raised base. No field measurement of tussock spacing or base height was found for either species
(Davy 1980's *Biological Flora* account of *D. cespitosa*, J. Ecol. 68:1075–1096, likely has one
and was not retrievable); the values are chosen so a tussock reads as a crown with ground around it
at 1 m cells, and are the first numbers to replace when a source turns up. Crowns placed by a stand's grounded pattern rather than a lattice are designed on [G299's page](sward-crowns-grounding.md).

**The stature rule** (`sward_site_form`, `SwardStature`): per cell, two scores — tall against
short, tussock against sod — each a bias plus weighted site terms plus a value noise; positive
chooses tall (tussock). The site terms and why:

| Term | Field | Default weight (tall, tussock) | Why |
|---|---|---|---|
| wetness | the mask's wet band (`wet_m` around a water body), or a stream's nearness over the riparian reach | +1.5, +1.5 | wet margins carry tall tussocks (tufted hair-grass, purple moor-grass, rushes) |
| steepness | smoothstep of the slope from 15° to 30° | −2.0, +0.3 | steep ground has thin, dry soil and carries short turf, mat-grass tussocks among it |
| shade | a palette layer's weight (`shade_layer`, none by default) | +0.5, −1.0 | woodland grasses are lax and loose, not tussocks; the woodland profile stays its own |
| mosaic | value noise on a 20 m lattice, −1..1 | 1, 1 | meadows are mosaics at 10–30 m (a stated choice, not a fit) |
| bias | — | 0, −0.35 | a level, dry, open meadow is half tall and half short, and mostly sod |
| band (G138) | `band_m`, metres | 3 m, both | the forms grade over a few metres rather than meeting on a line ("Where two forms meet", below) |

The weights and thresholds are design choices with stated defaults, not fits: the direction of each
term is the ecology's, the size is chosen so that a fully wet cell (1.5) outvotes the mosaic (at
most 1) and a fully steep one (−2) outvotes both.

**The meadow's forbs.** A share of the cells that hold a patch also stand a herb from the
understory's forms — the oxeye daisy (*Leucanthemum vulgare*, an MG5 hay-meadow forb; stems 20–90 cm
across the floras, 0.5 m here, `meadow/oxeye-daisy.flora.json`). The share defaults to **0.33**, a
species-rich hay meadow's; **0.1** is an improved pasture's. The sources give cover, not counts: the
condition sheets put herbs at 40–90 % of a species-rich sward and "other neutral grassland" above
20 %, and improved grassland below it; one forb a cell is a count standing for cover, and a 0.6 m
daisy covers far less than its cell, so the share understates the forbs' cover on purpose until a
forb of meadow cover exists. The herb's motion kind is `parts`: every forb is a run of the frame's
part-pose table and a CPU pose per part each frame, so a tile keeps at most `forb_tile_cap` (256 by
default, the ones of lowest hash) and the forbs stand in the nearest ring only. A `field` herb, posed
on the GPU like the sward, is the request that lifts both limits (flora.md, "Not yet").
**On the forest proof of concept's v36 (2026-11-09, `msvc-release`, `--raster hw --shadows rt`, the
batch's engine-only flags, four held views of 12 frames each, the GPU median of the last six).** The
before scene is v36's own sward entry (one form, tall fescue at 1,024 blades/m² in four density
classes); the after scene gives the entry the four forms at the same four classes (two variants each,
cooked by `engine-content flora`), the oxeye daisy at a 0.33 share and `forb_tile_cap` 1,024. Both on
one binary (the no-forms placement is eeb8077c's to the bit, so the binary is the pairing); every row
is an upper bound: the harness recorded other processes at 14–19 % of the CPU at 1080p, and at 4K
56 % of the CPU and **82 % of the GPU busy before** (another client outside the lock), 24 % and 0 %
after, so the 4K pair is not a cost.

| View | 1080p GPU ms before → after | 4K GPU ms before → after | Instances before → after (1080p) | Visible pairs before → after (1080p) |
|---|---|---|---|---|
| grass-clearing | 10.36 → 10.38 | 16.50 → 17.24 | 181,813 → 184,181 | 943,737 → 934,326 |
| forest-ground | 10.77 → 11.20 | 24.71 → 23.75 | 142,783 → 144,573 | 292,736 → 292,709 |
| open-ground | 12.38 → 13.37 | 22.01 → 22.57 | 122,618 → 127,777 | 757,905 → 713,734 |
| shore-fringe | 13.41 → 13.69 | 23.03 → 24.20 | 160,559 → 166,841 | 793,222 → 861,405 |

The scene's pairs stay at the placements' pair budget (16.7 million, 33 tile withholdings in both
runs), so the forms' fewer triangles per patch (3,840, 3,200, 3,072 and 2,560 near triangles at full
density against tall fescue's 5,120) do not show as fewer pairs here; the instances grow by the forbs
(1,800 to 6,300 in the near ring). Where the meadow is in view (open-ground, 1080p) the rasterizer
falls 0.26 ms (2.29 → 1.94 and 1.88 → 1.62: the short forms), and the resolve (+0.3 ms), the
deformed-vertex pool (+0.08 to +0.18 ms: the forbs' parts) and the ray tracing chain (+0.05 to
+0.4 ms) rise. A forb is visible at 1080p as a white speck: the daisy's 2 cm rays on a 0.5 m stem read
as a meadow only close up, which is the forb's shape, not the share.
## Where two forms meet: the transition band (G138, 2026-11-09)

The forest proof of concept's v37 (engine-needs item 27): the stature rule picked one form per cell
by the sign of a score, so where the 20 m mosaic crossed zero a tall-tussock patch met short sod along
a sharp curve, and "real meadows do grade at that scale over a few metres"; the request was a band in
which the score's magnitude near zero mixes the two forms by the cell's hash, "so the boundary dithers
over 2–4 m instead of being a contour".

**What the literature gives, read on 2026-11-09.** No source reached gives the width of the boundary
between a tall patch and a short one directly; what they give is the scale of the height mosaic itself,
which bounds it, and the shape a boundary is described by.

| Quantity | Source and location | Value taken | How it is used |
|---|---|---|---|
| Short and tall patches as one mosaic | Bakker, de Leeuw and van Wieren 1984, "Micro-patterns in grassland vegetation created and sustained by sheep-grazing", *Vegetatio* 55:153–161 ([doi](https://doi.org/10.1007/BF00045017)); the abstract as a web search quoted it (the indexing page, [Conservation Evidence](https://www.conservationevidence.com/individual-study/708), refused a direct read, 403) | "short, heavily grazed areas alternated with taller, lightly grazed patches, both having the same species composition", the micro-pattern "more or less stable"; recorded in permanent 2 × 2 m quadrats. No patch size or boundary width | The two statures are one sward's states side by side, not two communities with a gap: the boundary mixes them rather than separating them |
| The height mosaic's scale | Olofsson, de Mazancourt and Crawley 2008, "Spatial heterogeneity and plant species richness at different spatial scales under rabbit grazing", *Oecologia* 156:825–834 ([doi](https://doi.org/10.1007/s00442-008-1038-6)); abstract, as indexed by [AGRIS](https://agris.fao.org/search/fr/records/65dec49b0f3e94b9e5d11598); the publisher's page answered 503 three times on 2026-12-24 | mean patch size (range) of vegetation height in grazed grassland 2.1 ± 0.3 m; of grazing 2.4 ± 0.5 m, of droppings 3.7 ± 0.6 m | Height decorrelates within about 2 m, so a tall patch cannot fade into a short one over much more than one or two such ranges: 2–4 m |
| Boundaries as sigmoids | Hufkens, Scheunders and Ceulemans 2009, "Ecotones in vegetation ecology: methodologies and definitions revisited", *Ecological Research* 24:977–986, and the same group's sigmoid-wave method (*Ecological Informatics* 3:97–104, 2008); known only from a web search's summary of their abstracts, not read (asked for on 2026-12-24: the publisher answered 503, the university's repository gave no record) | a transect across a boundary is described by a fitted sigmoid, its width by the fit | The band's shape: the share of one form falls along a transect as a sigmoid (here a smoothstep, a sigmoid with compact support) |

The default is **3 m** from 95 % of one form to 5 % of it along a transect: the middle of the request's
2–4 m, and one and a half of Olofsson's 2.1 m height ranges. It is a stated choice consistent with
those sources, **not a measured boundary width**. Still to be read, with what each might give: Cid and
Brizuela 1998, *J. Range Manage.* 51:644–649 (tall-fescue patches under cattle; the full text was
refused, 403); the 2020 *Agronomy* 10:716 study of vegetation-height semivariograms under cattle and
sheep (ranges of 1–2.5 m by a search's summary; the page was refused, 403); the 1991 *Grass and Forage
Science* sward-stick study (variance at scales under 1–2 m by a search's summary; refused, 403);
McNaughton 1984, *Am. Nat.* 124 (grazing lawns), Adler, Raff and Lauenroth 2001, *Oecologia* 128,
van der Maarel 1990, *J. Veg. Sci.* 1, Fortin and others 2000, *Landscape Ecology* 15, Cadenasso and
others 2003, *BioScience* 53, and Herben and others 1993, *J. Veg. Sci.* 4, none reached in full.

**The shape is a dither of individuals.** Bakker's patches share their species, so the transition is
which state a patch of turf is in, not a mixture of densities or an intermediate height: each cell
keeps one whole form (its own cooked families), and near the boundary the form is drawn with the
probability the sigmoid gives at the cell's distance from the boundary. A gradient of height would
need forms between the four, which are not built.

**What the band does, measured (2026-11-09, `msvc-debug`, the forms tests).** `SwardStature::band_m`
3 m by default; the rule reads a cell's distance from the boundary as score over the mosaic noise's
gradient and draws the form by the cell's hash on a smoothstep that reaches 5 % and 95 % at half the
band to each side (flora.md, "Where two forms meet"). Along transects through 12 worlds of one 64 m
tile each, every patch put at its distance found by bisection on the score itself:

| Band asked | Tall against short, 95 % to 5 % | Tussock against sod, 95 % to 5 % |
|---|---|---|
| 3 m (default) | 3.04 m | 3.02 m |
| 0 (G137's line) | 0.225 m (one 0.25 m bin) | 0.225 m |

The band is the asked width where the mosaic draws the boundary; where a site field moves the score
too, it is narrower by the ratio of the noise's gradient to the whole (flora.md has the reason).

## The floor under a sward (G141, 2026-11-10)

The owner (2026-11-10): between sparse crowns the meadow's ground "reads low-poly and too shiny".
The cause was the `--sward-assets` bake: blade lines on one flat green, `0.35 + 0.65 cover` times the
blade's own colour, at a constant roughness of 0.70 — a floor that was the blade, drawn larger than the
blades above it. This section grounds what the bake now composes the blades over
([flora](../subsystems/flora.md#the-ground-under-the-sward-g141) has the rules).

**What the drawn sward covers.** Measured on the meadow's own recipes at 256 px a metre, with the bake's
16 samples a texel: the short-tussock recipe (mat-grass, 512 blades/m²) covers **2.3 %** of the ground
from straight above and the short-sod recipe (bent, 1,024 blades/m²) **6.2 %**; their drawn leaf area
index (one-sided leaf area over the cell, `TreeReport::leaf_area_index`) is a few hundredths. A
measured grassland's is about a hundred times that: **1.7 ± 1.2** across grassland sites (Scurlock,
Asner and Gower 2001, *Worldwide historical estimates of leaf area index, 1932–2000*, ORNL/TM-2001/268,
the grassland biome's mean). So from above the drawn sward is mostly its floor, and the floor is what
a person looks at between crowns: it has to be a floor.

**What a floor is made of, by form.** Ground-cover surveys of grassland classify each point of a
pin-point transect as live vegetation, litter or bare ground (the Canterbury and Waimakariri tussock
resurveys, Landcare Research, in the *New Zealand Journal of Ecology*'s tussock-grassland series). In a
short-tussock exclosure (Starvation Gully) bare ground fell to about **5 %** within five years while the
grazed ground outside stayed near **15 %**, litter abundant inside and sparse outside, and the same
grassland held about **17 %** bare ground in 1948; at a second (Cloudy Knoll) it fell from about 18 % to
about 8 %, was only slightly more outside, and there was little litter on either side (Basher and Lynn
1996, *New Zealand Journal of Ecology* 20(2):179-189, pp. 180-182, read 2026-12-24, © New Zealand Ecological Society; this page had it as
1999). Managed European grasslands show the same direction: heavily grazed short turf
opens bare soil and moss, lightly grazed tall stands accumulate litter (the grazed-and-cut bryophyte
comparison found with the same search). No survey found gives the three shares of the *floor* (the
ground that is not a live leaf) for each of the sward's four forms, so the shares below are **design
choices in the surveys' direction**: a tussock's floor shows soil between crowns and more of it where
grazed; a sod is a closed mat of thatch and moss with little soil; wet and shaded ground favours moss.

| Form | Thatch | Moss | Soil | Canopy LAI (design) |
|---|---|---|---|---|
| tall sod (red fescue, rank) | 0.70 | 0.25 | 0.05 | 4.0 |
| tall tussock (tufted hair-grass, lightly grazed) | 0.72 | 0.10 | 0.18 | 3.0 |
| short sod (bent, grazed lawn) | 0.40 | 0.52 | 0.08 | 2.0 |
| short tussock (mat-grass, grazed) | 0.50 | 0.20 | 0.30 | 1.5 |

Wetness moves half its value of the soil's share and three tenths of the thatch's to moss; shade three
tenths of the soil's and two tenths of the thatch's (`sward_floor_mix`). The canopy LAIs sit inside the
grassland mean plus two deviations, taller and closed swards higher.

**Their reflectance against the blade.** Visible reflectance alone cannot tell plant litter from
soil: only the 2.1 µm cellulose-lignin absorption separates them, and it fades as litter ages (Nagler,
Daughtry and Goward 2000, *Remote Sensing of Environment* 71: 207–215). Standing litter
disproportionately affects a grassland canopy's reflectance, and leaf area and angle are its main
controls (Asner 1998, *Remote Sensing of Environment* 64: 234–253; how either was read is not
recorded). So the floor's parts take linear albedos inside the visible ranges those papers' spectra span, as **stated design values**:
thatch (decaying, on the ground, not standing straw) **(0.20, 0.165, 0.10)**, rising to the red;
moss **(0.045, 0.075, 0.025)**; a moist organic loam **(0.085, 0.065, 0.045)**. The blade keeps its
material's (0.09, 0.22, 0.06). Roughness: thatch 0.80 (± 0.03 grain), moss 0.95, soil 0.92, the blade
its 0.70: the floor is the matte part of a meadow, which is what "too shiny" asked for.

**Why the floor is darker than the blades near the eye.** In the reference reels the ground between
grass crowns is dark: r01's grazed turf on the ridge and its tall flowering meadow, r24's tussock bank
and turf mounds, and the `grass-in-wind` frames' foreground clump (the reels under
`game_engine_local\inspiration\_frames\`) show shadowed litter and soil between thin lit blades, not a
lit floor. The floor under a canopy receives the light the canopy lets through, Beer and Lambert's
`exp(−k LAI)` (Monsi and Saeki 1953), with `k = 0.5` for a spherical leaf-angle distribution's
extinction (Campbell and Norman 1998, *An Introduction to Environmental Biophysics*, ch. 15; neither
opened, both read as restated: [crown shade](crown-shade-grounding.md#the-sources-and-how-far-each-was-read)). The
drawn blades cast almost none of it (they are never traced, and the cascades shadow only the nearest
metres), so the bake carries it: the near colour is the floor and the low leaves times
`exp(−0.5 · canopy LAI)`, floored at 0.25 — 0.47 for a short tussock, 0.37 for a short sod.

**The correction: the ground stands in for the undrawn canopy** (the coordinator, 2026-11-10). The
first version took the far colour from the *drawn* leaf area, so a field drawn at a hundredth of a
measured leaf area read as its floor from afar, olive-brown where reel r01's far meadow is green. A
real meadow's floor is hidden by leaves from above and is solid green at a grazing angle, so both
colours now come from the form's canopy leaf area (the table above), not the drawn one:

- **Near, the undrawn leaves.** Live leaf fragments over the floor, at the profile's widths and
  half its grown length, cover the ground from straight above by the gap law for the leaf area not
  drawn, `1 − exp(−0.5 (LAI_canopy − LAI_drawn))`, each darker by `exp(−0.5 L)` for the leaf area
  above it (Monsi and Saeki 1953). The floor's thatch, moss and soil fill the gaps in the shade.
- **Far, the canopy.** The cover along a 10° view, `1 − exp(−0.5 LAI_canopy / sin 10°)`, is 0.987 for
  the short tussock and above 0.996 for the others, so the far colour is the canopy's.

**The canopy's colour.** Green vegetation absorbs blue (chlorophyll and carotenoids, about
450 nm) and red (chlorophyll, about 670 nm) and reflects most near 550 nm; a fresh leaf
reflects about 0.04–0.06 of the blue and red and 0.10–0.15 of the green, and a closed canopy less,
its leaves shading each other (Asner 1998; the standard curve in Jensen, *Remote Sensing of the
Environment*, 2007, ch. 11; how either was read is not recorded). No measured band table for these species was found (the
turfgrass radiometry of Bremer et al. 2011, *Crop Science* 51: 2219–2227, could not be read), so the
values are **stated band means inside those ranges**, linear:

| Albedo | Blue | Green | Red | Used for |
|---|---|---|---|---|
| live leaf (`k_sward_leaf_albedo`) | 0.035 | 0.12 | 0.055 | the drawn blade's material and the baked live leaves |
| green canopy (`k_sward_canopy_albedo`) | 0.025 | 0.085 | 0.04 | the far colour |
| standing dead canopy (`k_sward_dead_canopy_albedo`) | 0.085 | 0.135 | 0.16 | the far colour's straw, by the form's `standing_dead` |

This settles the blade: its old (0.09, 0.22, 0.06) was twice a field leaf's green. Standing dead is a
design share by form (tall tussock 0.25, short tussock 0.15, tall sod 0.08, short sod 0.03), after
Asner's finding that a small share of standing litter moves a grassland's reflectance far.

**Measured on the bake** (the ground tests, 256 px a cell; the recipes the tests bake):

| Form (recipe) | Live cover, achieved of target | Cover at 10° | Near mean (linear) | Far colour (linear) |
|---|---|---|---|---|
| short tussock (mat-grass) | 0.530 of 0.516 | 0.987 | (0.049, 0.072, 0.028) | (0.058, 0.092, 0.034) |
| tall tussock (mat-grass) | 0.784 of 0.772 | 0.9998 | (0.035, 0.066, 0.021) | (0.070, 0.097, 0.040) |
| short sod (bent) | 0.642 of 0.608 | 0.997 | (0.039, 0.071, 0.024) | (0.044, 0.086, 0.027) |
| tall sod (bent) | 0.880 of 0.856 | 0.99999 | (0.034, 0.069, 0.021) | (0.050, 0.089, 0.030) |

The achieved cover runs 0.013–0.034 over the gap law (the tests hold it within 0.05): a texel's
cover is `1 − Π(1 − a)` over the leaves crossing it, which runs a little above the Poisson mean of
partial covers.

**The hand-off's mismatch, reported, not a target** (2026-11-10, `msvc-debug` engine-view, RTX 5090,
1280 × 720, `--shadows csm --shadow-distance 8 --time-of-day 11`, the short-tussock cook with two
variants, the machine shared with other agents' builds, which does not move a picture). One camera at
3.5 m looking at the ground 20 m ahead, the meadow as drawn with its ground at the near image, against
the same scene with no sward and the layer at its far colour (`detail_near_m` 0, `detail_far_m`
0.01); ground below the centre, left of the trail (columns 160–560, rows 420–720): drawn
**(0.0714, 0.0898, 0.0451)**, luma **0.0826**, green over red 1.26; far **(0.0787, 0.1061, 0.0497)**,
luma **0.0962**, green over red 1.35. The far ground is 16 % brighter and a little greener than the
drawn near sward: the far colour is the real canopy lit from above, where the near is the drawn
sparse blades over leaves and floor in their own shade. The first version's far colour, from the
drawn sward, was 14 % brighter than its near but olive-brown.
**Blades a tuft: measured, not yet rebuilt (G141 stage 4).** Today's short-tussock recipe draws 512
blades a square metre, 333 of them in 16 crowns (21 a tussock) and 179 as turf between; a near blade
is 3 segments, 5 triangles, a coarse one 2 segments, 3 triangles; the cell's 4,192 triangles are 2,560
near, 1,536 coarse and 96 card. Its widths are mat-grass's 0.5–1 mm (Kew GrassBase), so the blades
are already as thin as the species' leaves: **the lever is their number, not their width.** The
profiles' tiller densities are 5,815–7,414 a square metre for perennial ryegrass and about 3,080 for
tall fescue, and a grass tiller carries about three live leaves, so a measured sward holds some 9,000
to 22,000 leaves a square metre against the recipes' 512 to 1,024 — the 1–2 % of a measured leaf area
the ground's numbers above show. The step that keeps every rung's triangles: a near blade of 2
segments (3 triangles) carries 5/3 the blades on the near rung's 2,560 (853 a cell), and a coarse
blade of one triangle (a sliver from the base to the tip) puts those 853 on 853 coarse triangles,
under today's 1,536; the coverage must then be re-measured at the four views, since the near ribbon
loses its shoulder sample. It changes every sward's bytes (a `k_sward_version` bump and every pin in
`sward_tests.cpp` re-taken), which is why it was left for a row of its own rather than squeezed in.

**Floor, as drawn.** The first floor (a 3 cm Worley mosaic of the three parts with dark crevices) read
as camouflage polygons from a walker's eye; it was replaced before this commit by dead-leaf fragments
over a soft moss-and-soil underlay (flora.md has the layout), which reads as a litter mat.

**What this does not settle.** The baked live leaves stand in for the undrawn canopy as a flat image:
near the eye they have no parallax and no sway, which only more drawn blades give (solver needs 2.3
item 5, stage 4 above). The canopy and leaf albedos are band means inside the published ranges, not
a measured spectrum of these species. The floor shares and albedos are stated design values, not fits to
a plot survey of these forms; a photographed or scanned floor (a pack's `ground/thatch`, `ground/moss`
and `ground/soil` roles, which the bake already reads where a pack has them) would replace the
procedural parts.

## Rendering model and explicit approximations

[Jahrmann & Wimmer 2017 §§3–5](https://www.cg.tuwien.ac.at/research/publications/2017/JAHRMANN-2017-RRTG/JAHRMANN-2017-RRTG-draft.pdf)
uses curved blades and spatially grouped patches. [Wohllaib 2021 slides 24,28–30](https://archive.thedatadungeon.com/ghost_of_tsushima_2020/documents/gdc_2021/gdc_2021_procedural_grass_in_got.pdf)
uses Bézier curves and their derivatives, with fewer vertices at distance. Our 2–3 segments and
256 blades/m² are budget choices, not their counts or botanical densities. The rest axis turns
with authored horizontal curvature coefficient 0.15–0.55 and ±0.2 radians twist; arc normalization preserves leaf
length. This is not an EI beam solution. A whole blade translates inward to stay in its cell.

[Sanders, The Vegetation of Horizon Zero Dawn, GDC **2018**, slides 23–30,58,83](https://media.gdcvault.com/gdc2018/presentations/gilbert_sanders_between_tech_and.pdf)
documents distance animation, terrain colour data and distinct visual/shadow geometry. The 2017
procedural-placement talk is different. These motivate colour continuity and reduced shadow
work, not this engine's performance or its nearest-cascade policy.

Historical v4 ladder: 256 blades/m² × 5 triangles near, half as many × 5 coarse with width scaled by
paired nominal leaf area, sixteen clumps/m² × three quads (96 triangles). Default 2400
triangles/m² covers **all levels** (2016 at full density). Up to sixteen variants use independent
deterministic streams. Pairing adjacent headings, keeping the longer axis, avoids the directional
bias of discarding even lattice indices. Card tiles are 128 pixels with one-pixel margins;
the existing baker supersamples 4×4. The cutoff is explicit, default 0.5. These are budget knobs.

AO (base 0.35 to tip 1), thickness (0.5), hue (0.4–0.6), green RGB (0.09,0.22,0.06), roughness
(0.7), and dry share (0.1) are uncalibrated appearance inputs. A gradient is not measured patch
sky occlusion. Main's resolve does not yet read the hue bytes. The ground uses the same colour.

## Coverage against elevation (G136)

2026-11-08, `measure_sward_coverage_at` (the four-azimuth probe of `measure_sward_coverage` at
another elevation; 256-pixel orthographic frames fit to the patch, the card at its fitted cutoff),
the full-density reference patch (`solve_sward` defaults, seed 8801), the mean of the four azimuths,
`sward_tests.cpp`, "the card covers what the near form does at 10, 30 and 60 degrees":

| Elevation | Near form | Card | Card / near |
|---|---|---|---|
| 10° | 0.0797 | 0.0723 | 0.907 |
| 30° (the cook's fit) | 0.0493 | 0.0489 | 0.992 |
| 60° | 0.0389 | 0.0372 | 0.957 |

**What it decides.** The card the cook fits at 30° under-covers the near form by 9% at a grazing
10° and by 4% at 60°: its two vertical cards a bake group are sparse across a grazing view and its
top card edge-on. That is a tenth of the patch's own coverage, not bare ground, so the proposed
view-angle term in the shared mask function (a cutoff lowered as the view grazes) is **not built**:
it would buy at most those 9%, change the alpha test every path and the opacity micromaps share, and
the hand-off by distance (renderer.md, "The hand-off by distance") already puts the card past 21 m
alone, where a patch is a few pixels. The test holds the ratio within 10% at the three elevations.
What the measurement does not cover: the v36 scene's sparse families (`d25`, `d50`), whose cards
the "sparse-family card coverage" gap above names, and the card's look — flat, with no parallax —
which a coverage fraction does not see. If the owner's "flat paint" past the edge persists with the
hand-off in place, those are the next things to measure.

## Confirmed wire contract (owner, 2026-10-25)

One parentless part per blade in section 35. Section 36 stores **linear arc fraction**, 0..65535;
the engine applies the bend shape. Phase derives from part index and instance seed on the GPU.
Section **41**, no other new section, stores u8 unorm ao, thickness, hue, age. Section 37 has no
collider or structural flags. One `sward` catalogue entry covers all botanical profiles.

Caster policy is engine-side: no traced structures, one nearest cascade, rest pose. Current-main
measurements must label `--shadows csm --shadow-distance` as a stand-in. Density is a linear R
paint image through `TerrainMaskPaint`; placements read the same cooked mask. The entry's far
ends at ring 1's floor, with no placements in outer rings. Runtime paint and far-ground wind
sheen remain future work.

## Historical v4 measurements and unresolved acceptance, 2026-10-25

The CPU coverage probe rasterizes near geometry, coarse geometry and masked cards into the same
256² orthographic frame, at four cardinal azimuths and 30° elevation, with 4×4 samples per pixel.
These are geometric measurements, not timing claims. Ryegrass seed 8801, variant 0:

| Density | Coarse relative difference, four views (%) | Cards relative difference, four views (%) |
|---|---|---|
| 0.25 | -1.25, +0.98, +2.03, -0.53 | +9.16, +10.35, +5.95, +6.39 |
| 0.50 | -3.56, +0.47, -0.78, -0.88 | +6.72, +6.23, +8.03, +6.49 |
| 0.75 | -0.45, +2.05, -0.11, -0.69 | +8.85, +2.51, +8.35, +6.42 |
| 1.00 | -0.78, +0.09, -0.63, -0.23 | +3.79, +3.13, +4.74, +4.77 |

The first implementation used two-segment, double-width coarse ribbons and 64-pixel cards:
full-density coverage fell 4–13% and 31–33% respectively. Retaining taper resolution, pairing
headings, and fixing the card UV inset improved this. Lowering the 128-pixel card cutoff to 0.35
overshot by about 40%; it is not the fix. Sparse cards and all other species still need acceptance.
The full-density reference's near coverage is about 7.3% of this projected frame; it is not LAI.
The first eye-level capture looks sparse and repetitive, and is not accepted as a convincing sward.

The complete eight-variant family (32 patches, four densities) then measured these worst absolute
differences across its four views. This broader result supersedes any inference from variant 0:

| Density | Coarse worst (%) | Cards worst (%) | Full container clusters | Card-only form clusters |
|---|---|---|---|---|
| 0.25 | 3.85 | 20.67 | 26 | 3 |
| 0.50 | 3.56 | 13.65 | 46 | 3 |
| 0.75 | 2.95 | 9.27 | 64–67 | 3 |
| 1.00 | 2.01 | 9.79 | 86–87 | 3 |

At a completely occupied 16×16 m tile this is at most 22272 resident source pairs in ring 0,
768 in ring 1 and zero in later rings. These are container-pair bounds, not visible draw counts.
The card forms are now explicitly selected and validated as cards only; the ordinary one-pixel
20 m cut retained 19 clusters at full density and did not meet the representation contract.
Per-frame deformed bytes and the shadow delta still need the frame measurements, not these bounds.

A read-only POC check of `world/v10/understory.json` in the 64 m square x=[-250,-186),
z=[-480,-416), around its grass-clearing camera, found 3624 grass tufts, all marked clearing,
2707 occupied 1 m cells and 976 occupied 2 m cells. Light proxy min/mean/max was
0.0672 / 0.985495 / 1. This counts occupied source cells; it does not claim the new fixture
recreates the POC's density at every texel. No POC file was changed.

The initial 1600×900 offscreen diagnostic used main's CPU motion, CSM and shadow distance 8 m,
while compilation was active. It reported 227161 tail pairs of 16777216 (1.35%), 3486 flora
instances, 1703424 posed parts and 654365808 tail bytes. Its CPU pose mean was 8.33 ms, but
`machine_state` was null and GPU timings were zero: this is **not a quiet performance result**,
nor does tail storage equal visible deformed-pool bytes. It demonstrates why field sway remains
necessary. This v1 diagnostic predates the heading-paired ladder and guaranteed card-only form.

Development pins: section 41 moved from 11938167440745581753 (v1) to 660343445336747083
(v2, three-segment coarse ribbons) to 17839441404926445449 (v3, heading pairing). The eight-variant
geometry/attribute family pin was 3702055350956951526. Version 4 also fixes card roughness to
match blades/ground; the geometry pins remain v3's. Existing kinds retain their old bake defaults.

## Historical v4 static diagnostics and verification

The completed 32-patch meadow was flown at sky hours 12 and 18, wind strength zero, with
CSM and shadow distance 8 m. The sky record reports sun elevations 64.42° and 14.98°;
use `sun.sky`, not the legacy non-sky orbit fields. Eight marker images near 1/5/20/80 m
are in the external `sward/2026-10-25/meadow/captures-sun12` and `captures-sun18` folders.
The near ribbons remain sparse and the far handover is visibly discontinuous; these are
acceptance candidates, not accepted pictures. No 3/8 m/s or travelling-gust sequence is claimed.

Diagnostic stationary 0.5 s path, two repeats, 120 warmup frames and the harness's minimum warmup,
Windows `msvc-debug`, 60 s quiet wait, GPU lock held. GPU medians in milliseconds:

| Resolution | Shadows | Total | Shadow pass | Deform pass | Harness quiet | Other CPU start/end (%) |
|---|---|---|---|---|---|---|
| 1600×900 | off | 0.927 | 0 | 0.489 | false | 8.28 / 11.46 |
| 1600×900 | CSM, 8 m | 1.236 | 0.330 | 0.423 | false | 8.85 / 6.27 |
| 11520×2160 | off | 5.588 | 0 | 0.727 | true | 8.16 / 8.00 |
| 11520×2160 | CSM, 8 m | 8.261 | 2.199 | 0.819 | false | 9.72 / 12.17 |

These include the fixture's trees and terrain. They compare shadows off/on, not grass absent/present,
and the busy CSM runs are upper bounds, not isolated sward costs. In particular, 2.199 ms does not
establish the requested <1 ms shadow increment. The engine's nearest-cascade/rest-pose policy
is still absent. No frame-budget baseline is set from these debug diagnostics.

All four runs had 229125 tail pairs plus 5841 prefix pairs (1.40% of 16777216); visible pairs were
11034 at 1600×900 and 18062 at 11520×2160. CSM shadow pairs were 6114 and 39835 respectively.
CPU motion reported 1703601 parts for 3489 flora instances, and 654388384 tail bytes. The public
flythrough record does not expose actual deformed-pool bytes; tail storage is not that measurement.
Its `frame_loop.last_frame=-1` also means this stationary diagnostic is not the requested meadow
allocation proof with moving tiles and blowing wind. Full machine-state records and raw frames
are retained with each external `bench-*.jsonl`.

Validation: `msvc-debug test -Affected` passed all 122 selected tests (4968.58 s on the shared
machine), including lint/docs, renderer and the existing frame-loop paths. Linux Clang passed
all 25 selected tests (522.59 s), including both new deterministic pins; its two worktree volumes
were pruned. Clang required explicit f32-to-f64 promotions; those preserve the original arithmetic.
The final Windows follow-up rebuilt successfully and passed flora (247.70 s) after that portability-only correction; both deterministic pins remain unchanged.

The walking-height review also calls for layered fans: the authored outer-leaf fraction now
raises horizontal curvature from the inner leaf's 0.2–0.55 toward 0.9–1.25 and vertical droop
from 0 to 0.65 in the normalized quadratic axis. Arc length is still normalized to the source
range. These are appearance choices, not measured species mechanics. Cutting retains the first
upward crossing so an arched tip beyond the cut is removed. Coarse width fitting is limited to
0.75–1.25 of natural width and never modifies near blades. Near/card captures remain necessary:
four-view covered area alone did not reveal the earlier cell seams.

## Engine hand-back for walked tracks

The CPU compatibility fix makes structurally non-woody `sward` roots pushable, including part
zero. It changes no tree-root policy and allocates nothing new per frame. Its existing 12-tick
recovery is useful for contact verification but too short for the requested visible walked path.

The field-kind implementation should treat these as three independent concerns:

- Immediate contact: stamp swept actor capsules/feet in world coordinates and sample the result
  at each blade root. Bend by the section-36 arc weight, keep roots fixed, and apply the same
  deformation to every position reader through the deformed-vertex pool. No per-blade CPU state.
- High-quality visual history: retain direction and flattening in optional tiled storage, with
  authored recovery time and bounded spatial/temporal lifetime. Clear/reinitialize newly mapped
  tiles, handle origin movement and teleport explicitly, and test departure/re-entry. Low quality
  allocates no history field and schedules no history update pass. This is a proposed interface,
  not an implemented allocation or a sourced biological recovery constant.
- Lasting wear: authored/gameplay management state selects shorter/sparser grass and matching
  ground paint. It must not disappear when graphics quality changes. Mown, grazed and worn recipes
  now provide distinct asset states; the transient bend field must not silently rewrite them.

The root cell may have leaf overhang; use actual mesh bounds and do not shrink those bounds to
the placement footprint. Section 41 and the motion sections are unchanged. No new container
section is requested. Final field/caster integration and a terrain walking replay remain open.

The v5 isolated captures deliberately omit terrain, wind and shadows. Dense cover now fills
most of the walking-height picture; the old cell-edge seams are absent. Card forms still
flatten the canopy from elevated angles, even where covered area matches. Mown/grazed outputs
correctly distinguish clipped and uneven tips but remain sparse as standalone lawn geometry
(modeled LAI approximately 0.27/0.30 in these authored samples). A dense short-grass surface
needs further representation work within the draw/streaming budgets; simply claiming the
covered-area fit as visual acceptance would hide both defects. The external comparison page
switches identical near/card cameras among close, walking height and overview.

## Engine hand-back: field sway (R95)

**Done on the engine side, 2026-10-25** (roadmap R95; [renderer: the field kind](../subsystems/renderer.md#the-field-kind),
[the caster policy](../subsystems/renderer.md#the-caster-policy)). The `sward` catalogue row is
`FloraMotionKind::field` with the caster policy `{traced: false, cascades: 1, rest_pose: true}`.
The pool pass bends each blade about its root from a per-frame block (wind, gust field, flutter
clock, walker) and the blade table; no CPU state, no pose table run, no tail record. The walker's
push is the immediate-contact term of the list above, in the same pass with no history: walked-track
history and lasting wear stay open.

**The travelling gust, grounded.** The mixing-layer analogy for plant canopies puts the coherent
canopy-top eddies' streamwise spacing at about eight shear lengths, `Λx ≈ 8 Ls` with
`Ls = U(h)/U'(h)`, and their convection at about `1.8 U(h)`
([Raupach, Finnigan & Brunet 1996](https://doi.org/10.1007/BF00120941); [Finnigan 2000](https://www.annualreviews.org/content/journals/10.1146/annurev.fluid.32.1.519);
neither opened, their publishers answering 503 and 403 on 2026-12-24; both constants read as credited to
them in [a study of wind over emergent wetland vegetation, arXiv:1601.07960](https://arxiv.org/abs/1601.07960),
draft pp. X-12 to X-14 (no licence seen in its text). Its exponential canopy profile with `α = 2.8` gives `Ls = h/α`, a step made here
and not in its text, 0.63 m at its `h = 1.75 m`; its own fitted curves give `Ls = 0.58 m`). Chosen
numbers, and where they were traded:

| Quantity | Value | From |
|---|---|---|
| honami wavelength | 1.4 m | `8 h/2.8` at the owner's knee height, `h = 0.5 m` |
| honami speed | 1.8 m/s | `1.8 U(h)` with `U(h) = 1 m/s` on a mean day: an assumption, not a measurement |
| sweep wavelength | 57 m | the same rule for a 20 m forest edge upwind of a clearing |
| sweep speed | 4.5 m/s | `1.8 U(h)` with `U(h) = 2.5 m/s` at the forest top: an assumption |
| flutter | 1.26 Hz | the honami's own `1.8 / 1.4`, between Py et al.'s alfalfa 1.05 Hz and wheat 2.50 Hz |
| wave pairs | ±20° of the wind, shares 0.2, 0.2, 0.3, 0.3 | authored, so fronts break into patches rather than run as lines |

Lean and flutter amplitudes are the trees' (`0.6 + 0.8 g`, `0.25 + 0.35 g` of the compliance) and
the compliance is Tuft's 0.20: still compatibility values, not a measured blade EI (de Langre 2008,
above). The speeds do not scale with the wind's strength, which would make the phase jump by the
change times the clock; a turning wind re-phases the gust far from the world's origin (the mean lean
does not jump).

**Measured** (renderer.md, "The field kind", has the table and the machine's state): the cooked
dense meadow's flight at 1920×1080 went from 35.7 ms of GPU (13.0 ms cascades, 22.3 ms pool pass,
15.3 ms CPU posing, 2.6 GB of tail room for 4,514 card records) to 1.42 ms (0.11, 0.09, 0.14 ms, no
grass record), and at 11520×2160 from 60.1 to 6.9 ms; cascade pairs fell from 370,918 to 3,526 at
1080p. The POC's bounded 64 × 64 m dense sward, 173 ms of GPU on 51ef062a, draws in 7.6 ms
offscreen at 1920×1080 (4.6 ms cascades, 0.44 ms pool) and 23.9 ms at 11520×2160. A full-density
card container keeps 16 of its 1,040 blades once loaded (1,040 parts before). None of these is a
quiet run.

**Still open on the engine side**: section 41 in the resolve, not reached in R95's budget, is
G245's (`ao` on the sky's ambient, `hue` and `age` on the base colour; written 2026-12-22 behind a
switch that is off, [grass kinds](grass-kinds.md), section 10; `thickness` waits for R22);
walked-track history; a gust field that follows a turning wind without re-phasing.

## V5 asset measurements, 2026-10-25

Independent 256² four-view coverage measurements of seed 8801, variant 0, after fitting with
128² probes. These are geometry/coverage results, not frame timings. Each isolated stand has
64 copies of its patch, no terrain masking gaps, wind zero and shadows off; raw 1600×900
captures use matching near/card close, walking-height and overview cameras. Camera overview
is at 10 m for inspection, closer than the intended outer-ring card use. The table is these
seven authored recipes, not a claim that every species/density/seed has been accepted.

| State | Rendered blades/m² | Modeled LAI | All-rung triangles | Coarse max difference (%) | Card max difference (%) | Full/card clusters |
|---|---:|---:|---:|---:|---:|---:|
| Dense | 1024 | 3.531 | 8288 | 0.71 | 1.79 | 348 / 3 |
| Dense low | 384 | 1.303 | 2400 | 0.00 | 3.29 | 103 / 3 |
| Mown | 1024 | 0.265 | 10096 | 0.91 | 1.08 | 411 / 3 |
| Grazed | 768 | 0.304 | 7186 | 0.48 | 2.24 | 296 / 3 |
| Trodden | 192 | 0.034 | 1976 | 2.15 | 2.90 | 83 / 3 |
| Clumps | 192 | 0.454 | 1578 | 0.61 | 1.55 | 69 / 2 |
| Tall | 768 | 3.202 | 6240 | 0.50 | 2.14 | 262 / 3 |

Counts include geometric near/coarse rungs and actual nonempty card groups. Budgets conservatively
reserve every possible group and a cut-end triangle for every blade; a blade already below the
cut height stays pointed. The lower actual mown/grazed triangle counts follow from those uncut
leaves, not dropped cuts. Reference raw data and 42 PNGs live in the external
`sward/2026-10-25-v5/final-showcase`, with `comparison.html`, `measurements.json`, individual
recipes and provenance. The low recipe gives up coverage; it is a candidate, not a final quality
policy. The full patch library and ground transitions remain to be visually accepted.

V5 deterministic pins: section41 **8707601967473198806** and eight-variant geometry/attributes/
fitted-cutoff family **2792296357357641801**. Linux Clang reproduced both and passed all 25 selected
tests (649.46 s, 11m43s including build); its two worktree volumes were pruned. The focused CPU
contact regression passed 12 assertions. Windows `msvc-debug test -Affected -Base 84e83f84`
passed all 122 selected tests (3861.44 s), including renderer, content, viewport and frame-loop
checks. Committed content makes the current affected selector choose the whole suite.

Build notes: after the Sward schema grew, MSVC incremental links reported LNK1236 for existing
fern/companion object members in several consumers. Recompiling those objects was not sufficient
for every consumer; clearing only this worktree's `.ilk` files completed the links. No shared
compiler cache was purged and no compiler-cache launcher was enabled here. In the recipe-driven
PowerShell cook, the parameter `$Recipe` and local `$recipe` collide case-insensitively; the
local must use `$swardPatch` so a hashtable is not coerced to the parameter's string type.

The dense terrain family also cooked successfully: two variants at each of 25%, 50%, 75% and
100% density. Across these eight patches, the independent four-view maximum is 1.21% for the
coarse ribbons and 2.82% for cards. Full-density modeled LAI is 3.531/3.422; exact source values
and per-patch counts are retained in external `dense-meadow/family-measurements.json`.

The dense terrain replay completed with raw captures inside the stand, at the 5 m walking view,
20 m and 80 m. Near cover is continuous and the authored trail stays clear. The 80 m image has
an obvious card-to-ground boundary; the shared colour source alone does not make the transition
invisible. This remains a failed visual acceptance item. Captures use the RTX 5090, `msvc-debug`,
1600x900, wind zero, sky hour 12 (sun elevation 64.42 degrees), CSM with 8 m shadow distance as
the temporary stand-in for the absent caster policy. They are not quiet benchmark runs:
`machine_state=null`, `quiet=false`, uncollected GPU timings are zero. Do not interpret those
zeros as measured costs.

The final replay record retains 7,861,937 motion parts and 2,616,732,832 motion-tail bytes;
tail storage is not deformed-pool bytes. Final ring instances are `[0,1310,0]` and pairs
`[0,3930,0]`, with 5841 prefix pairs. These are final-camera values, not peak near-view counts.
They do not establish the pair/shadow budget. `frame_loop.last_frame=-1` likewise supplies no
allocation proof. The dense path still needs the engine's GPU field motion, explicit pool-byte
statistics, quality ladder and quiet frame-budget run. All camera, scene, density, provenance,
PNGs and the complete record are in external `sward/2026-10-25-v5/dense-meadow`.

The owner selected **mostly knee height** for the first tall-grass walkthrough on 2026-10-25.
Use that visual target for the dense/tall variants and subsequent stem/seed-head work, keeping
botanical dimensions within the cited species ranges. Waist/chest-height stands are not the
default acceptance target. This is an art-direction reference, not a new botanical constant.

### Next representation experiment

AMD's [procedural grass example](https://gpuopen.com/learn/mesh_shaders/mesh_shaders-procedural_grass_rendering/)
uses curved blades grouped into patches, reduces blade count while increasing width with distance,
and applies root darkening and spatial colour variation. Its later
[procedural generation sample](https://gpuopen.com/learn/work_graphs_mesh_nodes/work_graphs_mesh_nodes-procedural_generation/)
replaces dense patches with quads for its sparse LOD. These are concrete examples of multiple
representations, not evidence that one technique is universal across AAA games or a performance
prediction for this renderer.

For short turf, the next proposed comparison is a baked dense basal layer plus a smaller set of
geometric leaves, against a higher-count geometric patch, with identical footprint and cameras.
The source lawn used for baking can be denser than the runtime mesh. This is a proposal prompted
by the sparse clipped captures, not an implemented new tier. For tall cards, test vertical fans
and additional depth samples against the current three orthogonal planes: covered area must be
accompanied by elevated-view silhouette and parallax review. Both experiments must retain one
appearance source for near geometry, cards and ground. ComfyUI leaf-material variants can then
be compared through that same bake route; unrelated whole-grass textures would not establish
cross-tier consistency.

## Local-main integration, 2026-10-25

The owner authorized a targeted merge check, with the full matrix deferred to tonight's run.
The combined tree includes main `4a48e749` (tree maturity and rock detail). Main's tree catalogue
IDs remain unchanged and sward is appended after alder; the resolved maturity validation path
also validates sward. Both new test families and registrations remain present.

Independent branches had reserved G88 three times. Tree maturity keeps G88, rock detail is G89,
and sward is G90. Historical external capture labels and commit subjects retain their original
G88 label; the checked-in references now use the unique rows.

The scoped checks use existing controls: debug flora, geometry, scene generation, world,
scene collision, lint and docs; release counterparts plus the frame-loop allocation test,
renderer flora/motion/streamed-tail cases, authored streaming viewport cases, flora/content
canonical determinism cases and a live sward cook; one filtered Linux Clang run. No global gate
policy is changed. The unrelated Windows suites, remote GPU matrix and full frame-budget set
are deferred at the owner's request. Results are recorded when these integration checks finish.

Integrated debug checks: flora, geometry, scene_gen, world, scene_collision and both lint checks
passed (the eight-entry run took 470.92 s). Its docs check found three old G88 heading anchors;
those were corrected and `dev.ps1 docs` then passed (256 pages, 5753 links). Both sward pins
remain unchanged on the combined tree. No code fix was needed after conflict resolution.

Integrated release checks passed: 9/9 CTest entries including frame-loop allocations (169.81 s),
20 focused renderer cases / 1999 assertions, 4 authored-streaming viewport cases / 82 assertions,
and 9 flora/content determinism cases / 578 assertions. Cases outside those source-file filters
were deliberately not selected. The live release dense cook passed and retained source hash
2250113272344848541, 348 full clusters and 8288 all-rung triangles.

Linux Clang passed all 9 selected integration entries (358.75 s; 6m29s including build).
Both deterministic sward pins remain unchanged. The persistent gate's volumes remain warm.
The tested code is integration commit `51ef062a`; the follow-up changes only this record and
roadmap status. Raw results and the reproducible release harness are retained under external
`sward/2026-10-25-v5/integration`. This focused gate does not close the open grass visual or
performance acceptance items, nor claim the deferred full matrix has run on this tip.

Grass shadows under traced shadows, what other pipelines do and what the clearing costs: [grass-shadows-2026-10-31.md](grass-shadows-2026-10-31.md) (G119).

## The steps between the sward's levels (G236)

2026-11-28, roadmap G236 (the owner: grass needs "good LOD levels ... that aren't jarring"). This
section makes "jarring" a number, takes the baseline, finds why the worst step is a step, and
records the mend.

### The measure

`systems/renderer/tests/sward_steps_tests.cpp` ("each hand-off's step") and its tool
`sward_steps.h` (held by "the tool's colour, step and walk arithmetic", no GPU). The fixture is the
test's own: the default full-density patch (`solve_sward` defaults, perennial ryegrass, seed 8801,
1 m cells), an 800 m ground quad of soil-and-litter brown (a stand-in for G141's floor, said as
one), and three strips of patches turned by the golden angle: 4 x 4 at H1's distance, 4 x 4 at the
band's centre (25 m) and 16 x 24 at 160 m. Each strip is drawn **one frame before and one frame
after its level changes, with everything else held**: the same eye, the world clock at 0 (so the
same gust phase), no accumulation, `lod_fade` 0 (the levels themselves: the cross-fade spreads a
step over 10 % of the distance, it does not size it). The level is forced through the frame's LOD
threshold (`FrameDesc::lod_px`): 0.5 against 1.5 px for H1 (2 px until the mend's read: from
10 m up at 1080 rows it reached the card rung on the strip's far side, whose switch is about 2.5
times H1's distance; at 4K both draw the coarse rung alone), 1 against 1000 px for H2, and the
strip moved out of view for H3; the case checks by the ids' cluster levels that each side drew the
level it was asked for. Nine configurations: the owner's `--raster rt --shadows rt` and the
second column's hardware rasterizer with the cascaded maps; a walker's eye (1.7 m) and 10 m up;
flat and a 15 degree slope; noon (60 degrees) and a low sun (10 degrees) with and against the
light. The bounce is off on the fixture: it is a cache with a history, and the two sides of a pair
would then measure its convergence. `ENGINE_SWARD_STEPS_HEIGHT=2160` runs it at 3840 x 2160; the
suites run it at 1080 rows.

Per pair, over the **window** (the strip's pixels on either side): coverage (the strip's pixels,
after over before); **ΔE\*ab (CIE 1976)** between the mean colours of the strip's pixels and
of the whole window, a mean being the mean of linear light converted once to CIELAB (sRGB
primaries, D65, the CIE's ε and κ), where 2.3 is the usual just-noticeable difference (Sharma
2003; how it was read is not recorded); the top edge's rise, the mean over columns of the topmost
strip pixel, in pixels and cm at the strip; and the share of the window whose pixel moves by over
10 ΔE\*ab (this row's own uncited threshold, well above the noticeable, so it counts redrawn
structure rather than shading noise). Along a walk
(CPU, `crossings_per_second`): the patches a second whose centre crosses a hand-off's distance
inside the frame, at 1.4 and 4.5 m/s on a 1 m lattice, which the tool's case holds to the flux
v 2d sin(half-angle) within 5 %.

### The hand-offs, counted from the code

| | From | To | Where | How |
|---|---|---|---|---|
| H1 | near rung (1,280 triangles a patch) | coarse ribbons (768) | the near form's DAG, by projected error and coverage error (`lod_selects`) | one frame, dithered over ±10 % of the threshold |
| H2 | near form | card form (96) | the band `renderer.flora.sward_near_m` ± `sward_fade_m`/2, 21 to 29 m | blade by blade and group by group across the band (G136) |
| ramp | card form | near form | a tile coming into the inner ring | 30 frames (`k_handoff_ramp_frames`); nothing where the ring reaches past the band |
| H3 | card form | nothing (the ground's own layer) | the next ring's outer edge, 150 m or more | one frame, a patch at a time |
| | near form's card rung | | 62 m at 4K, past the band's end | never drawn in the inner ring |
| | motion | rest | `renderer.flora.field_rest_m` (120 m) | a fade of the wind's share; not a level |

### The baseline, 3840 x 2160 (main 2d9ed3189's sward; the same run twice, byte for byte)

The CPU cut of one patch from a 1.7 m eye: the near rung to 5.5 m, the coarse ribbons from there,
the near form's own cards from 63 m. The near form's cut over a walker's meadow (624 one-metre
patches in the frame out to 29 m): 488,448 triangles.

| Configuration | H1 at 5.5 m: coverage, ΔE strip / window, edge, changed | H2 at 25 m | H3 at 160 m: ΔE window, changed |
|---|---|---|---|
| traced, walker, noon | x1.015, 0.37 / 0.27, -0.12 cm, **58 %** | x0.91, 2.16 / 1.38, -0.4 cm, 82 % | 13.5, 100 % |
| traced, walker, low with | x1.015, 0.19 / 0.25, -0.12 cm, 44 % | x0.91, **3.28** / 2.74, -0.4 cm, 71 % | 10.1, 71 % |
| traced, walker, low against | x1.015, 0.88 / 0.65, -0.12 cm, 45 % | x0.91, 3.09 / 2.56, -0.4 cm, 71 % | 13.1, 74 % |
| traced, walker, slope noon | x1.010, 0.60 / 0.43, -0.28 cm, 58 % | x0.93, 1.63 / 0.75, -0.8 cm, 80 % | 14.1, 100 % |
| traced, 10 m, noon | not seen (the eye is never 5.5 m from it) | x1.09, 3.58 / 2.04, +1.9 cm, 90 % | 13.6, 100 % |
| traced, 10 m, low against | not seen | x1.09, 1.06 / 0.83, +1.9 cm, 76 % | 11.1, 71 % |
| maps, walker, noon | x1.015, 0.28 / 0.15, -0.13 cm, 57 % | **x0.55**, 2.59 / 4.50, **-5.3 cm**, 83 % | 14.5, 100 % |
| maps, walker, low against | x1.015, 0.78 / 0.58, -0.13 cm, 41 % | x0.55, 1.61 / **9.25**, -5.3 cm, 77 % | 16.6, 76 % |
| maps, 10 m, noon | not seen | x0.56, 4.13 / 4.71, **-14.7 cm**, 91 % | 14.5, 100 % |

At 1920 x 1080 (the suites' run) H1 is at **2.75 m** and the rest alike: H1 39 to 57 % changed at
x1.00 coverage; H2 x0.94 to 0.96 traced and x0.47 to 0.51 on the hardware rasterizer.

Along a walk at 3840 x 2160, patches a second changing level in the frame: H1 11.5 at 1.4 m/s and
36 at 4.5 m/s; entering the band 38.5 and 126 (inside it a patch's share moves 0.29 and 0.94 % a
frame); H3 304 and 981.

**What H3's row is not.** The fixture's ground is a stand-in brown, so H3 measures grass against
soil (10 to 17 ΔE\*ab); the world's ground past the ring is the sward's own top view over G141's
floor, and the step there is that bake against the card. Measuring it needs the G141 ground under
the fixture: owed.

### Which step is the worst, and why it is a step

**By pixels redrawn, H1** (ranking the steps by the pixels they redraw a second is this row's own
choice of what jars most), under every configuration that sees it: half the strip's pixels change
by more than 10 ΔE\*ab while its coverage and mean colour hold (x1.01, ΔE under 1), so it is not a
change of tone but of **structure**: the blades are redrawn as other blades, about 4,500 pixels a
patch at 4K, eleven to thirty-six patches a second, **5.5 m in front of the walker** (2.75 m at
1080p), where the grass is largest on the screen. H2's changed share is higher but it is spread
over the band's 8 m (0.3 to 0.9 % of a patch a frame), and 175 pixels a patch; H3 is 2 pixels a
patch.

Why it is there, from the code and the patch's own DAG (the case prints it):

| Level | Clusters | Triangles | Own error | Parent error | Coverage own / parent |
|---|---|---|---|---|---|
| 0, the near rung | 29 | 1,280 | 0 | 3.8 mm | 0 / 12 mm |
| 1 to 6, decimated | 18 to 1 | 640 to 20 | 3.8 to 5.5 mm | to 12 mm | 12 / 12 mm |
| 7, the coarse ribbons | 21 | 768 | 12 mm | 0.1 m | 12 / 150 mm |
| 8, the cards | 3 | 96 | 0.1 m | none | 150 mm / none |

- **The coarse rung's coverage error was its geometric error, judged at the foliage threshold.**
  `bake_chain` (`flora.cpp`) gave the geometric rung `coverage = level.error`, 2 w_max = 12 mm,
  and the cut accepts a transition when its projected geometric error is at most 1 px **or** its
  projected coverage error at most `renderer.lod.foliage_px`, 5 px. So the blades went to the
  coarse ribbons where 12 mm is 5 px, five times nearer than where it is a pixel: 5 m at 4K and
  2.5 m at 1080p instead of 25 and 12.4 m. The coverage error is the impostor chain's measure of
  what a *card* changes at the pixel; a geometric rung changes shape, which the geometric error
  already says.
- **The near rung was decimated before the first authored level.** `build_cluster_lod_levels`
  decimates the finest as any mesh is, and cuts the chain where its error reaches the first
  authored level's: six levels of blades collapsed at 3.8 to 5.5 mm of error, down to 20
  triangles a patch, most of its coverage gone. They were kept off the picture only because they
  inherited the coarse rung's coverage word, which handed the whole patch past them; mending the
  first cause alone would have drawn them from 8 to 25 m.
- **A patch switched whole**: one sphere for the patch's transition, so a 1 m square of blades
  changed at once.

The other two, measured and left: **the card is darker** than the blades it replaces under the
owner's tier (L\* 24.6 to 22.5 at noon, 25.5 to 22.4 with a low sun behind; lighter against the
sun, 21.0 to 23.9): the card's baked normal faces its plane where the blades' lean, which the
low sun weighs most. And **on the hardware rasterizer the card form covers half the near form**
(x0.55 at 4K, x0.47 to 0.51 at 1080p, the top edge 5 to 15 cm lower) where the ray path covers
x0.91: both read the same built atlas (2 built textures, 0 decoded), the rays at level 0 and the
rasterizer at the footprint's level, so the mip chain's coverage, held for the atlas as a whole,
is not held for a 128-texel tile seen at 10 texels. Both are rows of their own (below).

### The mend (k_sward_version 9)

Two changes, both in the sward's build, both full forms and not shortcuts:

1. **The levels nest by bake group** (`solve_sward` fills the chain's elements: each near blade's
   triangles name its group and the group's coarse ribbons name it too; the cards are one element
   over all of them), so the flora build takes `build_cluster_lod_hierarchy`, as the alpine mat
   and the trees do: **no decimation runs**, the near rung's parent is the coarse rung, and the
   blades hand over on the spheres of the coarse level's cluster groups, a group at a time across
   about a metre of distance rather than a patch at once. Those groups are runs of at most one
   cluster's worth under one card group; at the default recipe they are one bake group each (16
   a square metre) only because a group's coarse ribbons fill more than a cluster, so a sparser
   recipe hands over in fewer, larger pieces. The CPU cut changes in four 0.25 m steps from 24.75
   to 25.5 m at 4K. **The cards are one element** and not sixteen: the hierarchy builder cuts a
   level into runs of at most 64 vertices, and sixteen card elements of 12 vertices pack 5 + 5 +
   5 + 1, four clusters where the patch's card rung had three, one more pair for every card-form
   instance (every far patch of a world's sward). One element clusters as three again (the flora
   case "the levels nest" holds it: 3 clusters, 96 triangles); the per-group spheres it gives up
   are those of the coarse-to-card switch, at 62 m at 4K, past the near form's band.
2. **The coarse rung's coverage error is its geometric error times the foliage threshold's
   default over the geometric one's** (5 px / 1 px; 0.0599976 m for the default patch's 12 mm,
   as the half float the container keeps), and the blades stay blades until their coarse form is
   a pixel off. The switch is where d - r = e P min(1 / `lod_px`, 5 / `foliage_px`), so this is
   the geometric rule while `renderer.lod.foliage_px` is at most five times `lod_px` (a frame's
   `lod_px` and the view and shadow LOD scales keep the ratio; only the tunable changes it); a
   coarser foliage setting brings the step back nearer, at 10 px to half the distance, which is
   what a coarser foliage setting asks for.

**Before and after, 3840 x 2160** (the same case, main's sward against the mend's; the patch's
DAG after is three levels, 35 + 28 + 4 clusters as first built and 35 + 28 + 3 with the cards as
one element, coverage words 0 / 60 mm, 60 / 150 mm, 150 mm):

| | Before | After |
|---|---|---|
| H1's distance from a 1.7 m eye | 5.5 m, the patch at once | 24.75 to 25.5 m, a group at a time |
| H1, traced walker noon: coverage, ΔE window, changed | x1.015, 0.27, 58 % of 124,909 px | x1.058, 0.58, 53 % of 4,755 px |
| pixels redrawn a patch at H1 (changed share x window / 16) | about 4,500 | about 160 |
| ... a second at 1.4 / 4.5 m/s (x patches a second) | 52,000 / 163,000 | 7,400 / 24,000 |
| H1 from 10 m up | not seen | x1.00, ΔE window 0.38, 58 % of 5,306 px |
| H2, traced walker: coverage | x0.91 | x0.96 (the near side is part coarse now) |
| H2, maps walker: coverage | x0.55 | x0.58 |
| clusters a near patch (its pairs a sward instance) | 91 | **66** (67 before the cards were one element) |
| clusters of the card rung (a card-form instance's pairs) | 3 | **3** (4 before the cards were one element) |
| triangles a near patch's container holds | 3,404 | **2,144** |
| the near form's cut over the walker's meadow (624 patches to 29 m) | 488,448 triangles | **716,848** (+47 %) |

The card side of H2 and the whole of H3 are unchanged to the printed digit, as they must be:
the card form's triangles and shading did not move (with the cards as one element they are
clustered as main's were, three clusters, where the first build of the mend had four). The case
holds, in every configuration, that H1's two sides drew the near rung alone and the coarse rung
alone, H2's card side the card rung alone, and H3's handed strip nothing; that H1 is no nearer
than 0.97 times the coarse rung's geometric error times the projection (12.1 m at 1080 rows,
where main's sward handed over at 2.75 m); and that a device measured at least one configuration.
Flora's no-driver case "the levels nest" holds the DAG itself: three levels, the leaves' parent
coverage and the coarse rung's own five times its geometric error, no cluster between, and the
card rung's 3 clusters and 96 triangles. Reverting the coverage line in `flora.cpp` fails both.

**H2 here is not the band's two instances.** The fixture has no hand-off pair, so its H2 is the
near form's own DAG forced to its card rung (`lod_px` 1000): the rung the card form is cut from.

**The coarse width was fitted for a nearer switch** (open, not refitted tonight). `fit_lods` fits
the coarse ribbons' width against 128-pixel projections, where a 1 m patch is about 16 m away at
4K, and the switch is now at 25 m; H1's coverage step grew from x1.015 to x1.058 (its ΔE over the
window from 0.27 to 0.58, still under 2.3). A fit at the new distance is the next step for H1.

**At 1920 x 1080** (the suites' run) the switch moves from 2.75 m to 12.25 to 13 m and the near
form's cut over the walker's meadow draws 537,728 triangles. The before row there is cut by the
frame: the view looking 30 m ahead sees the ground only past 2.9 m, so the old switch fell at the
frame's bottom edge, half out of view. After it, H1 is inside the view and redraws about 200
pixels a patch (57 % of 5,538 over 16) against about 900 before, at 23 patches a second against
5.5, so about as many pixels a second at 1080p and seven times fewer at 4K: **the mend is the 4K
picture's**, and at 1080p it trades a step at the frame's edge for a smaller one inside it.

**What it costs.** The blades stay blades out to where their coarse form is a pixel off: the near
form's cut over a walker's meadow draws 47 % more triangles at 4K (at 1080p the switch is at
12.4 m, so less), and the pool pass poses those vertices.

- **Where the owner's tier pays.** Under `--raster rt` a sward's *drawn* entries are built into
  the ray tracing chain every frame from their pool blocks ([renderer](../subsystems/renderer.md#the-ray-tracing-chains-memory)):
  one cluster structure a drawn cluster, so that work follows the drawn clusters, and they rise
  more than the triangles. A patch drew 21 coarse clusters from 5.5 to 25 m and now draws 35 near
  ones there. Over the walker's meadow the case counts 20,757 drawn clusters at 4K (33.3 a patch)
  against about 21.3 a patch before (derived from main's DAG: its 29 near clusters to 5.5 m, its
  21 coarse ones beyond; about 13,300), **about +56 % clusters against +47 % triangles**; at 1080
  rows it counts 18,290 clusters and 537,728 triangles.
- **Pairs and containers.** Every near-form sward instance holds 27 % fewer pairs (91 clusters to
  66: the decimated levels are gone), which the cull pass walks, and the card form's 3 are as they
  were. The container holds 37 % fewer triangles, but a container is a recipe's and not an
  instance's: a few hundred kilobytes over a world's recipes, not memory that grows with a field.
- **The bound.** The near rung reaches 12 mm x 0.9605 a row of the frame, about 0.0115 m a row,
  give or take the group spheres' radii and places in the patch (the case's cut: 12.25 to 13 m at
  1080 rows, 24.75 to 25.5 m at 2160), so its cost grows with the rows
  squared until that reach meets the band's end at 29 m, at about 2,500 rows; from there the whole
  near form is the near rung, 624 x 1,280 = 798,720 triangles for the walker's meadow (11 % above
  the 4K figure). A view three screens wide at 2160 rows (11520 x 2160) as one projection at the
  same 55-degree height widens the frame's half-angle from 43 to 70 degrees, which multiplies the
  meadow's patches, and so its triangles and clusters, by about 1.6; as three 16:9 views, by 3.
- **The frame time.** The walker's meadow at 3840 x 2160, `--raster rt --shadows rt` with the
  bounce (guide, memory and micromaps on), swaying, no accumulation, main's binary against the
  row's in interleaved flights: at 1.4 m/s the median frame is 16.280 ms before and 16.220 after,
  noise (the traced primaries 0.42 ms cheaper, the ray tracing chain 0.37 ms dearer, nearly all
  of it cluster structures); at 4.5 m/s 16.574 to 16.691 ms (+0.12, the same sign in both pairs);
  the chain's memory 2,799 to 3,033 MB. Measured beside others' load with the owner's session
  locked, so read as differences and not as costs, and on an earlier tip of the row, which built
  four card clusters a patch where the tree now has three, so the memory is an upper bound.
  `k_sward_version` moves, so this row does not load the staging with its tip.

**Where the owner stands.** Any sward at 3840 x 2160, walking: before, a ring of grass about 5 m
ahead (2.5 m at 1080p) where blades change shape as the walker passes; after, no change of form
nearer than the band (21 to 29 m), where the near form already hands to the cards. At 4K H1 (24.75
to 25.5 m) now sits inside that band, so the band's patches part blades, part coarse ribbons and
part cards; at 1080 rows it is before the band (12.25 m), and above about 2,500 rows the near form
never draws the coarse rung at all. On the tree's
own scenes, `content/test-scenes/meadow` (its README cooks the recipes) at a walker's height, the
ground 3 to 8 m ahead.

### Not measured tonight, and rows proposed

- **H3 against the ground's own layer**: the fixture's ground is a stand-in; the step past the
  next ring is the card against G141's top view, which needs that bake under the fixture.
- **The ramp frame by frame on the GPU**: counted on the CPU only (a tile's 4,096 patches fade in
  over 30 frames, 3.3 % of each a frame); with the inner ring past the band (1.2 tiles, flora.md)
  it fades in blades that are beyond the band and draw nothing.
- **The forest staging's stand**: not flown (the tip moves the sward's version), and no stand of
  the staging is known to be a meadow filling the view.
- **The card's tone** (proposed): the card is 2 to 3.5 L\* darker than the blades at noon and with
  a low sun behind, lighter against it; its baked normal faces its plane, where the blades lean.
- **The card's coverage on the rasterizer** (proposed): x0.55 of the near form on the hardware
  rasterizer and the vertex path against x0.91 on the ray path, the atlas's mips held to its
  coverage as a whole and not per tile; the second column's and the baseline tier's worst step.
## Cells that tile and a ground image that wraps

G257, 2026-12-05. The owner on `short-sod-habit` from a standing eye (2026-12-04): "the square
tiling ... the gaps and geometry would look strange in a real game". The row named two faults: a
grid of seams a metre apart from above, and lighter blotches at a walker's eye taken for cells of a
lower density class. **What G257 mends is the gaps over a field painted full and the seam; the
row's fault (a), whole cells of another class where the painted density changes, is open** (below,
"Not mended", and G272).

### The measure

Four captures of the walked meadow (the short sod with its habit, cooked by G261) at 3840 x 2160,
the owner's settings (`--raster rt --shadows rt`, the bounce with its guide and memory, the
accumulation, micromaps), the sway off, the camera held 4 s at 15:00, main's binary of
2026-12-04 against the meadow's own cooked root: the owner's stand (6, 1.7, 8) looking to
(0, 0.3, -12); a standing eye over the painted blob of 0.165 under the birches, (-18, 1.7, -2) to
(-18, 0.2, -12); the same blob from (-18, 9, -2); and 5 m straight down over painted 1.0 at
(20, -15). Every pixel is carried to the ground along its ray (fov 55 degrees, the ground's own
height field) and binned by the square it lands in, 1 m and 0.25 m, in linear luminance (Rec. 709
of the decoded sRGB). **The blotch contrast** is the bins' coefficient of variation and the mean of
`|La - Lb| / ((La + Lb) / 2)` over neighbouring bins, over the bins 2 to 15 m from the eye, three
ways: where the painted density is full within a metre, where it is the blob's constant 0.165, and
where it changes within a metre — the place the fault was named. **The seam contrast** from above is the luminance
profile against `x mod 1` and `z mod 1`; on the cooked data it is the drawn leaves' cover in the four
texels along each edge of the ground image's top view against its middle's, and the step in cover
across the image's wrap against the mean step between neighbouring texels.

### What it found

**The walker's blotches are gaps, not classes.** Painted 1.0 picks the full class in every cell (the
pick between classes is certain there), yet the owner's stand shows lighter sharp-edged polygons over
the whole field: the ground image read through the gaps between square patches turned at any angle
and moved up to a quarter cell. On a full tile of the placement's own fixture 0.159 of the ground
lies outside every patch's square. Whole-cell steps of class exist only where the painted density
lies between classes: the blob under the birches (0.165: bare cells beside a quarter's leaves), the
trail's feather and the pond's thinning.

**The seam is the overhang cut at the cell.** The bake drew the patch alone, so the leaves past each
edge were lost and none came in from the neighbour. On the walked meadow it is faint: from 5 m
straight down the luminance along the cells' edges stood -0.034 (x) and +0.003 (z) of the middle's,
and the cooked full class's ground colour (`d100-v0`) was 3.6 % and 4.4 % darker in its four edge
texels and stepped 1.23 and 1.11 inner steps across its wrap. On the test recipe's denser short sod
(16,384 sliver leaves a square metre) the top view's cover read 0.80 and 0.74 of its middle's along
its edges and stepped 1.28 and 1.33 inner steps across the wrap.

### The mend

- **A settled cell tiles** (`sward_placement.cpp`, `settled_class`): where a cell's density from the
  mask lies within half a step of its 8 bits of the top class, or of a family's own where the entry
  names no forms (so 127 and 128 of 255 are both the half class's), the cell draws that class for
  certain — the pick is given the class's density, not the code's, which at 64 of 255 had drawn the
  upper class in 0.4 % of cells — and its near form stands at the cell's centre turned a whole number
  of quarter turns, from the same hash stream as before. A run of such cells leaves no ground outside
  a patch's square (0.159 before, 0 after, the case below). A cell between two classes keeps the free
  turn and the quarter-cell move, and so do its gaps: a field painted at a constant density between
  classes is as bare between its patches as before (the moved case says how much). The decision
  reads the mask alone, not a bank's thinning: the stream's margin keeps or drops a patch and never
  moves the ones it keeps (`sward exclusion: a stream's bed and banks are bare and its margin is
  sparser` holds that), so a full field's margin thins by whole cells on the grid — the same fault
  as classes meeting, below.
- **The card keeps the free turn.** Its two planes stand on the patch's own x and z, which a quarter
  turn keeps on the world's: every card of a settled field would face world X or Z on the cell grid,
  the banding the free turn was added against (flora.md, "Grass sward (G90)"). Ring 1's card and the
  inner ring's twin of it take the free turn wherever the near form takes a quarter; the card stands
  for the patch as a whole, and the gaps were the near band's. **The trade**: in a settled field a
  near form and its own card no longer share a turn (the card stands 0 to 90 degrees from it, from
  the same hash draw), so through the hand-off band (G136) the near form's leaves fade under a card
  whose picture of them is turned. Before G257 the two shared one turn. Not measured; the owner's
  eye on the hand-off band over the painted-full field, from the owner's stand, decides it.
- **The top view wraps** (`sward.cpp`, `bake_sward_ground`): the patch's eight copies a cell away are
  drawn under the bake's own depth test, the cell's own first, so a tie keeps the triangle it always
  did and a bake of one copy is the old bake to the byte (seen: the pin returns). The dense sod's
  edges now cover 0.997 and 0.936 of the middle and the wrap steps 0.98 and 1.00 times an inner step.
  `k_sward_version` 10.

**The cases.** `sward: cells of a certain class tile the ground a quarter turn at a time (G257)`:
every near form at its centre, quarter turns four ways alike, the bare share under 0.001, and the
cards' turns uniform over eight eighths of the circle. `sward: a code half a mask step from a class
settles on it, for certain (G257)`: at 128 and at 127 of 255, half a step above and below the half
class, every one of the 4,096 cells at its centre, on a quarter turn, drawing the half class's near
form (at a tolerance of 1/512 neither code settled; handed the code's density instead of the
class's, the pick drew the full class in about 16 cells at 128 and nothing in about 16 at 127).
`sward ground: the drawn leaves' top view wraps at the cell, edges as the middle (G257)`: the mean of
the four texels along each edge within 0.10 of the middle's for the top view's cover and within
0.02 for the luma of the colour the cook writes, and the step across the wrap under 1.15 inner
steps for both. The bounds were set after the result, between the two states they tell apart (cut:
cover 0.80 and 0.74 of the middle, luma 0.969 and 0.961, wraps 1.28 and 1.33 for the cover and 1.27
and 1.40 for the luma; wrapped: cover 0.997 and 0.936, luma 0.9997 and 0.994, wraps 0.98 and 1.00,
1.02 and 0.97). Without the wrap the cover's band and both wrap steps fail; the luma's band, whose
floor under the leaves keeps it near its middle, fails only at its own tighter bound. The 6 % the
wrapped rows still lack is the patch's own and no wrap mends it: 0.96 of the middle at the first
edge and 0.91 at the last, where the crown lattice's last row holds 34 crowns of 37 (1,366 crowns on
a side of 37); exact tiling lines that row up on the cell grid, one edge in four a cell. It belongs
to the patch solve, not the placement: G263. **Fault (a) is stated, not held**: `sward: a step in
the painted density steps by whole cells (G257, stated for G272)` paints a field full on one half
and 42 of 255 on the other and prints how the two columns of cells beside the step draw (the full
class, the half or nothing), so that G272's mend is seen to move them; it bounds nothing.

**The capture, after** (the standing eye over the blob, the tip's cook in a root of its own, the
same settings; 1 m and 0.25 m squares, before → after). Both measures are given: the coefficient of
variation of the squares' means over the view, and the mean and 90th percentile of the contrast
between neighbouring squares.

| Where the painted density is | 1 m cv | 1 m pair contrast | 1 m p90 | 0.25 m cv | 0.25 m pair contrast | 0.25 m p90 |
|---|---|---|---|---|---|---|
| full | 0.323 → 0.356 | 0.114 → 0.092 | 0.267 → 0.218 | 0.402 → 0.420 | 0.097 → 0.060 | 0.259 → 0.110 |
| the blob's constant 0.165 | 0.417 → 0.417 | 0.185 → 0.185 | 0.704 → 0.704 | 0.875 → 0.875 | 0.137 → 0.137 | 0.375 → 0.375 |
| changing within a metre | 0.360 → 0.365 | 0.136 → 0.130 | 0.283 → 0.313 | 0.447 → 0.450 | 0.100 → 0.089 | 0.289 → 0.241 |
| full, 20 to 60 m (the cards) | 0.508 → 0.520 | 0.197 → 0.200 | 0.549 → 0.552 | 2 m: 0.387 → 0.394 | 2 m: 0.209 → 0.215 | 2 m: 0.626 → 0.634 |

The full field's contrast between neighbours falls by two fifths at 0.25 m and its tail by more than
half: the gaps were what the fine squares saw. **Its coefficient of variation rose**, 0.323 → 0.356
at 1 m and 0.402 → 0.420 at 0.25 m: the squares' means spread more over the view while neighbours
agree more, which is a slower variation across the field than the gaps were. Its cause is not
found; one candidate is that a settled patch now faces one of four ways and the sun lights the
four alike within a cell but differently across larger runs. The blob reads the same to three
places, because its cells are still bare beside a quarter's leaves: fault (a) is open, and the
capture shows it as before, square-edged bare ground under the birches. Where the density changes
both measures barely move. The card field past the hand-off is unchanged within its noise; no
banding was seen there (its cards keep the free turn).

**From the owner's stand** (the walker, 20 s held, the sway on, the first interleaved pair's
last frames): over the painted-full field the 1 m squares' cv 0.264 → 0.286 and their neighbours'
contrast 0.093 → 0.049 (p90 0.232 → 0.102); the 0.25 m squares' cv 0.296 → 0.254 and contrast
0.114 → 0.038 (p90 0.317 → 0.079); where the density changes, cv 0.359 → 0.372 and contrast
0.222 → 0.226; the cards 20 to 60 m away, cv 0.411 → 0.420 and contrast 0.170 → 0.175. The capture
shows the full field even and the trail's edge still a staircase of whole cells, with the ground
showing through the cells between classes beside it. Three interleaved pairs at the owner's settings,
each before then after, the frame's median (p95) and the board's busy watts (median over samples at
half load or more): 14.74 (15.16) → 14.52 (14.76) ms, 429 → 433 W; 14.51 (14.80) → 14.82 (15.13)
ms, 434 → 426 W; 14.80 (15.04) → 14.51 (14.87) ms, 426 → 433 W. Beside other builds (34 to 70 % of
the CPU others'), so upper bounds; the sides cross over from pair to pair, and the change costs
nothing a frame or the board can be told from noise, as the unchanged triangles say it should.

**The seam, after**, on the walked meadow: from 5 m straight down the cells' edges stand +0.009 (x)
and -0.013 (z) of the middle's luminance (-0.034 and +0.003 before); the cooked full class's ground
colour (`d100-v0`) is +0.1 % and -0.7 % in its four edge texels (-3.6 % and -4.4 % before) and steps
1.06 and 0.92 inner steps across its wrap (1.23 and 1.11). The capture's and the cases' numbers move
the same way: the band's deficit and the wrap's excess go to within the image's own variation.

**What it costs**: the triangles a patch are unchanged: the full class's patch draws 16,384
triangles (a budget of 17,975) in 868 clusters over 53,829 vertices before and after, in its
three levels; only the ground images and the placement's places and turns change.

**After the merge (2026-12-05, batch 85's gated binaries).** The walked cook shows the mend without
being cooked again, because the places and turns are the renderer's: G261's cook of 2026-12-04 and
a cook of the same recipe by the merged binaries, drawn by the merged binaries from the owner's
stand and from 5 m above (20, −15), differ by more than 24 of 255 in no sampled pixel (0.4 and 0.5 %
by more than 8, the ground images' edges), where the old cook drawn by batch 84's binary and by
batch 85's differs in 6.2 %. So the scene to walk is the one already cooked, on the new binaries.

### Not mended: classes that meet within a field

**Fault (a) was open at G257's merge; G272 takes the route below** ([Classes that meet within a
cell](#classes-that-meet-within-a-cell)). Where the painted density lies between classes a cell still draws one whole
class, picked by its hash, so a blob of 0.165 is bare cells beside quarter-dense ones and an edge
steps by cells. The renderer already has the rule a shoot that would mend it: the hand-off by
distance (G136) keeps a per-instance share of a patch's parts in a stable order from each blade's
hash (`deform.slang`, `order < keep`, the keep from `handoff_keep` in `scene.slang`). What stands in
the way is that the keep is a function of distance alone, lives in a file the resolve includes, and
runs only where the pool poses a patch. G272 takes that route: a per-instance density share beside
the hand-off's (one more factor in `handoff_keep`'s product, set by the placement from the painted
density against the class it drew, so a cell drawn from the upper class thins towards the painted
value), and a far form that follows it. A cheaper step on the way, not
taken: the pick's threshold drawn stratified (each 2 x 2 block of cells a permutation of four strata)
rather than from the cell's hash alone, which keeps the mix unbiased and breaks the white noise's
clumps of one class into single cells, but leaves the metre step itself. The walked meadow also
paints no gradient: its blob and edges hold three values, 0, 42 and 255 of 255, so every class
boundary there is a hard line before any pick.

## Classes that meet within a cell

G272, 2026-12-05 (batch 86). After G257 the owner's walked meadow is even where it is painted full
and its seams are gone, and **the trail's edge is still a staircase of whole cells**: a cell between
two density classes drew one class whole, picked by its hash, so a field painted at 42 of 255 (the
blob under the birches) was bare cells beside half-dense ones, and every painted edge stepped by
metres.

### The share

- **A cell draws the class above its density, thinned to it** (`sward_placement.cpp`,
  `share_family`). Where the pool poses the patch — the inner ring, and a read outside a world —
  the cell's class is no longer a pick: it is the lowest class at or above the painted density
  (after the bank's thinning, G135), and the **density share** `density / class` is the share of
  the patch's parts the renderer keeps. A cell painted at a class's own density (within G257's half
  mask step) is that class whole, a share of exactly one, and draws main's bytes. Every such cell is
  certain, so every one stands at its cell's centre on a quarter turn and the field tiles (G257's
  settled cells, now all of the inner ring's): the gaps between freely turned patches that a field
  painted between classes kept are gone with the pick.
- **Five bits, rounded by the cell's hash.** The share is a code `c` of 0 to 31, the parts kept
  `(31 - c) / 31`, rounded up or down by stream 13 of the patch's hash so that a field's codes
  average its share (`thinning_code`): unbiased, as the pick was, but within a cell's parts instead
  of by whole cells. A code of 31 (a share under 1/62) places no patch.
- **Where it rides.** `scene_gen::Placement::handoff` keeps its role in bits 0-1 and the code in
  bits 2-6 (`k_handoff_thin_mask`, read through `handoff_role` and `handoff_thinning`), carried by
  `renderer::SceneInstance::handoff` to the record. **`gfx::InstanceDesc` does not grow** (96
  bytes): its `band` word held `from` and `to` in centimetres, sixteen bits each; it now holds `to`
  in its high half as before, the band's width in bits 0-10 (`from` is `to` less it, the same whole
  centimetre: no hand-off moves) and the code in bits 11-15 (`gfx::k_band_thin_mask`). The width's
  eleven bits hold 20.47 m, so `renderer.flora.sward_fade_m` refuses more than 20.46 m (it took
  100, and a wider band drew narrower unsaid). A record with no role keeps the code alone. (G278
  took bit 10 for its edge and keeps the width in 2 cm steps in bits 0-9: [A painted edge that is
  not the cell grid](#a-painted-edge-that-is-not-the-cell-grid).)
- **One more factor of the keep.** `handoff_keep` (`scene.slang`) and its mirror `gfx::handoff_keep`
  multiply the hand-off's share by `handoff_density`, exactly 1 for code 0, so a share of one
  changes no bit of any keep (a product, which no compiler contracts); with no role the keep is the
  share alone. `deform.slang` runs the keep for an instance with a role **or** a code, with the
  hand-off's order (an independent stream of each part's hash), so the parts a share keeps are a
  nested set and the near form's blades and the card's bake groups thin alike. A thinned instance
  is never put at rest (`field_rests`, both mirrors): its rest pose is every part.
- **Ring 1 and the far forms are outside the pool's reach** and by default keep the pick, the free
  turn and the move: at a class edge their cards draw whole cells of one class, as before, and the
  inner ring's thinned cards hand over to them at the ring's edge, where the expected density is the
  same and the cells' pattern is not. Behind the entry's `far_share` they draw cooked steps of the
  class instead ([The far card's steps (G275)](#the-far-cards-steps-g275)).
- **The forbs keep their cells** (G140, G167): a cell's drift follows the pick's answer and the
  moved centre the cell had, so the community's cover and every plant's place are main's.

**What reads the share, and what does not.** The traced picture and the traced casters read it
wherever the pool poses the patch: the per-frame cluster structures are built from the pool's
positions, so a part the share drops is zero area to every ray (G136's rule). The cascaded maps draw
a caster from the pool too, except where a caster is drawn at rest (the species' `shadow_rest`
policy, or past `renderer.flora.rest_pose_cascades_m`): there the whole class casts, as the
hand-off's band does today. The ground's bake is the class recipe's top view, one image a layer:
the share changes which parts are drawn over it and not the image, as the pick never changed it
either. With the flora motion off (`renderer.flora.motion=false`) the pool poses no field and
nothing thins: neither the hand-off nor the share, so the inner ring draws each cell's upper class
whole, denser than its paint (the blob at 42 of 255 draws the half class in every cell), where
the pick drew the paint's density on average. No setting gives the pick back in the inner ring.

### What holds it

Cases on the placement over cooked-data fixtures (`sward_tests.cpp`, `sward_forms_tests.cpp`,
`sward_exclusion_tests.cpp`), taken on MSVC and reproduced by Clang 18 and GCC 13:

| Case | With the share | With it taken out |
|---|---|---|
| a step to 42 of 255 between the empty and the half class: the two columns east of it | 128 cells of 128 the half class at code 20 or 21 (0.355 or 0.323 of the parts); their mean within 0.001 of 42/255 | 37 half, 91 bare |
| a gradient from 0 to 255 over 64 m: neighbouring cells' contrast (\|a - b\| over their mean) | 0.038 | 0.458 (ring 1's pick, unchanged: 0.458) |
| the same: the worst step between column means (the paint climbs 0.0157 a metre) | 0.020 | 0.133 |
| the same: mean drawn density, ring 0 against ring 1 | 0.498 against 0.492 | 0.492 both |

The bounds stand between the two columns: contrast under 0.08, worst column step under 0.025,
means within 0.015. A field painted at a class's own density draws main's placements to the bit and
code 0 everywhere; a share of one changes no bit of the keep (the CPU mirror, every distance); and on
the card the shares 0.68, 0.35 and 0 draw fewer, fewer and no pixels of a patch, read whole and
streamed alike, a role's band past the patch drawing what no role draws (`handoff_tests.cpp`). Taking
the placement's share out fails the first two cases, and taking the code out of `deform.slang`'s
test fails the card's. A bank's margin keeps every cell now and draws the factor's share of its
parts (0.5 to 0.75 of them, as it kept that share of whole cells). Two pins moved, both the inner
ring's: a whole read of four classes over a graded field, which now draws the two classes above the
field's densities (0.29 to 0.71) where the pick drew three, and the four forms' inner ring with the
community; the far ring's pin did not move.

**What it costs.** Nothing is cooked again: the classes' patches are the same bytes (`k_sward_version`
stays 10), and only the placement and the renderer change. A thinned patch keeps the class's
triangles, its dropped parts drawn at zero area as the hand-off's are, so a cell that drew nothing
and now draws a share costs a whole patch of its class. On the walked meadow (`g257-habit`, the
owner's settings at 3840x2160, the walker's path, 300 frames, batch 85's gated binary against this
change, three interleaved pairs, the GPU lock held, the affected tests running beside on the CPU)
the field placed 5,740 patches where it placed 5,710 and the visible pairs rose 0.9 % (217,322 to
219,281); the frame's median went from 14.95, 14.70 and 14.83 ms to 15.29, 14.82 and 15.10 ms,
0.12 to 0.34 ms slower in every pair (about 1.6 %), the p95s overlapping (15.7 to 16.9 ms), at 436
to 440 W before and 434 to 440 W after (the board's busy median over each flight's own run).

**What the owner's captures show.** Under the birches the blob painted at 42 of 255 was bare cells
beside quarter-dense ones; it is an even thin cover now. **The trail's edge reads more as the cell
grid than it did**: its paint steps from 0 to 255 between two mask points a metre apart, so the
cells along it lie between classes and before this change were each a whole class or nothing,
moved and freely turned, which broke the line into a ragged staircase; now every one stands at its
centre on a quarter turn and draws its share, so the staircase is the grid's own, straight-sided,
with a few thinned blades in the corner cells. A ragged edge back is a choice between the moved,
freely turned thinned cell (and the gaps G257 measured between such patches) and the grid; it is
the owner's to walk, and is not made here.

**Not mended here.** The share is a cell's: a painted edge that runs across the cells' grid still
steps by whole cells where the paint itself steps, now from the paint's density on one side to the
paint's on the other instead of from bare to full. The walked meadow paints three values (0, 42 and
255 of 255), so its trail is still a line of 1 m cells, each side drawn at its paint. G278 mends
it, next.

### The far card's steps (G275)

Written 2026-12-22 and built on 2026-12-24, its cases passing with no driver; **no meadow has been
cooked with the steps and nothing has been drawn**, every number below is arithmetic, and the switch
is off. The fault: past the inner ring
a field painted thick to thin is a mosaic of light and dark 1 m squares, seen from 98 m up at 64
degrees down and from standing (the roadmap's G275 row), because each cell draws one whole class or
the one below it.

**Steps, not a threshold.** A card's own alpha threshold raised by the share was the other way, and
is not taken: the traced card is drawn through opacity micromaps baked at one cutoff, its atlas's
mips are held to that cutoff (G248), and every mask test would have to read the instance. A step is
a mesh, so nothing downstream learns anything: no pose, no shader, no word.

- **What is cooked.** A patch's card is one group of three cards a bake group, 16 a square metre. A
  recipe's `card_steps` (0, left out of the key) writes that many thinner cards beside
  `distance.clusters`, the top sixteenths: `distance-s09.clusters` is nine sixteenths of the patch's
  drawn leaves. The groups are taken in one order, an ordered dither's thresholds over the patch's
  square moved and mirrored by the patch's hash, and a step keeps the start of the order whose
  leaves are nearest its share, so **each step's groups are among the next one's** and those left
  out are spread over the square. A step carries the patch's materials, texture records and images,
  so a class has one atlas on the card (`sward_card_step`, `build_sward_card_step`).
- **What a cell draws** (`far_card`). Between one class and the next stands a ladder: the class below
  whole, the steps of the class above that are denser than it, the class above whole. The paint lies
  between two rungs and the cell's hash rounds it, with odds that make a field's mean its paint's:
  the pick between classes over a finer ladder. It is the near form's own draw (stream 13), so both
  round the same way. The classes 0.25, 0.5, 0.75 and 1 take 15, 7, 5 and 3 steps. **The thinnest
  class takes all fifteen**: the walked blob, 42 of 255, lies under it, where a ladder that stopped
  at the lowest class would leave cells bare as the pick does.
- **Where it stands** (`far_share`): `centred` on its cell with the free turn; `moved`, the pick's
  place and turn; `quartered`, on the near form's quarter turn. Three words, so the turn and the move
  are each judged with and without on one cook. The inner ring's card of an evenly painted cell is
  the same step (code 0), and under `centred` and `quartered` at the same place and turn, so a cell's
  groups do not change as its tile crosses the ring's edge. Centring asks the exclusion and the
  bank's factor (G135) at the cell's centre, as the inner ring does.

**What it leaves.** A cell a painted edge crosses (G278, G282) or a block lays (G308) keeps its own
card in the inner ring and is one even step in ring 1: a painted edge finer than a cell past the
hand-off is G308's fifth stage. The forbs keep the pick's cells. Section 41's hue is the leaf's and
does not move.

**The meshes, counted by hand** for the cook's eight variants with sixteen occupied groups: 30 steps
a variant (15 + 7 + 5 + 3), so 240 meshes beside the 64 the four classes have. A step of k groups is
6k triangles, 12k vertices and at least 3k / 16 clusters, rounded up: a variant's steps are 1,866
triangles, 3,732 vertices and 73 clusters, and the eight variants' 14,928, 29,856 and 584. At 34
bytes a vertex (12 the float position, 6 the grid's, 8 the attributes, 4 and 4 the motion's and
section 41's records) and 104 a cluster that is 1.08 MB, and the triangles' indices under 0.11 MB
more. **The motion's parts are more than all of that**: a step keeps its patch's whole list, one part a
drawn leaf and one a group, not the kept cards' alone. At 1,024 leaves a square metre that is at most
14,816 parts a variant and 118,528 in all, 1.90 MB on the card (16 bytes a part, uploaded for every
field mesh, placed or not) and 3.79 MB on the CPU and on disk (32 bytes). The mesh table and one
deform record a mesh add 27 KB; the opacity micromaps of the 14,928 triangles are not worked. Keeping
only the kept cards' parts would save most of it, but may move what a mesh's parts decide (its
compliance, its padding, its rest), so it waits for the cook's own count. On disk each step's file
repeats the class's two encoded images, which a cold derived-data root builds the one atlas from; the
cook's provenance and the files say how much.

**What walks every mesh**, by a search of the renderer's and `gfx`'s sources for such loops, names and
context read and no time taken: none was found that every frame runs whatever the scene does. The
nearest is the texture bound's evaluation, which clears a value a mesh and tests each when the view
changes, the eye has moved half its lead or 60 frames have passed. The sway's levels copy a float a
mesh when a slot's region is stale; the wind's padding is refit when the wind passes its thresholds;
four words a mesh are cleared when a tile comes in; a skinned scene copies the deform table, 240
records longer, each frame.

**Instances**: the mean number of cards drawn a cell is the pick's, but more cells stand, each with
fewer cards. At 42 of 255 the pick stands 0.66 of the cells at three clusters, 1.98 pairs a cell; the
steps stand every cell at ten or eleven groups, two or three clusters, 2.54.

**What should hold it** (`sward_far_share_tests.cpp`; no driver). A field painted 0 to 255 over 64 m:
every metre strip's drawn mean within 1 % of its paint (of an eighth, where the paint is thinner);
neighbouring cells' contrast (|a - b| over their mean) under 0.1 with the steps and over it with the
pick. The 0.1 is the bound the crowns' page holds
([sward crowns](sward-crowns-grounding.md)), where it is worked for a repeat a standing view cannot
tell from chance: **it is borrowed, not a source's figure for a contrast between squares** (nor is it
one there), and what contrast of neighbouring squares the eye does not see at this distance is a
reading still owed. G272 holds the inner ring to 0.08 by the same measure, above. The thresholds this
tree cites, a colour difference of 2.3 and Lightcuts' 2 % of a light, are of a colour or a light as
seen, and this case measures drawn density: they can judge the picture, not this number. The
other cases: the steps nest and hold their share; a cell's card is one mesh, place and turn on both
sides of the ring's edge; and off, an entry that names steps has the meshes and the placements of one
that names none, and a recipe without `card_steps` its key. **`off` in the cook script is not the
cook it always was**: it asks for the steps, so the patches' recipes and keys move (their meshes do
not) and only the drawing is the pick's. The files of before are the script's with no `-FarShare`.
The two sides of the ring's edge drawn on a device are `sward_steps_tests.cpp`'s: three evenly
painted tiles past the hand-off, as the inner ring places them and as ring 1 does, from a walker's
eye and from 10 m, traced and with the maps. Under `centred` and `quartered` no pixel may differ,
under `off` some must, `moved` prints its count, and a painted gradient prints its step with no bound
yet. It has not been run on a card.

**What is owed before it is on**: the look from both stands, from the window (offscreen captures draw
the far sward otherwise, T378), and the walked meadow's frame at 3840 x 2160 under traced primaries,
each `far_share` against `off`. If the squares read as a banding on the cell grid with the cards at
their centres, `moved` gives the free turn and the move back and keeps the steps.

## A painted edge that is not the cell grid

G278, 2026-12-06 (batch 87). After G272 a painted gradient is an even thin cover, and a hard
painted edge (the walked meadow's trail, W222's ground) is the cell grid's own staircase: each cell
the edge crosses draws its share evenly over its whole square, so the drawn density is one number a
metre and the edge is straight-sided with right-angled corners. The paint itself is not: the mask
is read bilinearly between its points (`scene_gen::mask_sample`, the ground's own formula), so
inside a cell the trail's edge is a ramp along its own line.

### What the keep follows

The row named two routes: the density read at each part's own root, or the cell's read jittered by
the part. **Neither fits the record as it is.** A part's root is known only to the pool pass, the
mask lives on the CPU (nothing on the card reads it), and the record has the band word's thinning
code and nothing else of the cell's paint: `gfx::InstanceDesc` stays 96 bytes and its other words
are full. So the placement reads the paint where it already reads it and hands the card a *shape*,
not a paint:

- **Nine points, read where the centre is read.** For a cell of 1 m whose patch the pool poses
  (the inner ring and a whole read) the sward samples the mask at the cell's corners, its sides'
  middles and its centre (`cell_paint`, the same mask tile as the centre, clamped to it), with the
  bank's factor the centre took. On the walked meadow's half-metre mask the nine are mask points; a
  cell whose nine agree is not looked at again. A cell the trail's edge crosses can read nothing at
  its centre and still draw: the centre is one of nine.
- **One shape, coded in five bits.** `scene_gen::edge_share(code, x, z)` is a feathered line across
  the patch's square, in the patch's own frame: bit 3 of the code says whether the line runs across
  the patch's x axis or its diagonal (x + z), bits 0-2 place it at one of eight positions inside the
  square, a part keeps everything a quarter metre past the line on its +x (+x+z) side, nothing a
  quarter metre short of it, and a ramp between (`k_edge_feather_m`, 0.5 m), and bit 4 says whether
  the kept side keeps the whole class or two thirds of it (the blob's 0 to 42 under a quarter
  class). With the cell's quarter turn (G257 chose it by the hash; here `fit_edge` chooses it) that
  is eight directions, eight places and two heights. The code rides where the share's code does,
  and bit 7 of the placement's `handoff` (`scene_gen::k_handoff_edge`) says the five bits are an
  edge and not a share. The patch still stands at its centre on a quarter turn, so the field still
  tiles (G257).
- **Where it applies.** A cell is an edge where its paint spans at least 0.6 of the class at its
  densest point (`k_edge_span`: the trail's 0 to 255 spans the whole class; a field graded 0.42 a
  metre, the forms' pinned fixture, 0.56 at most, and stays even) and the best of the 4 x 16
  turns and shapes misses the paint, read bilinearly at an 8 x 8 of the cell's points, by at most
  half what the even share does (`k_edge_fit`, squared, summed). The cell then draws **the class at
  its densest point**; an even cell draws the lowest class at or above its centre, as before. 1 m
  cells only: the card lays the shape over a patch a metre square, and a 2 m entry stays even.
- **On the card.** `gfx::k_band_edge`, bit 10 of the band's word, carries the bit (the width now
  in 2 cm steps in bits 0-9: 20.46 m still, the tunable's limit, and an odd centimetre of width the
  step below it, so `from` moves up a centimetre at most); `handoff_density_at` in `scene.slang`
  and its mirror `gfx::handoff_density_at` (`scene_gen::edge_share` operation for operation, which
  a case holds to the bit) read the code as the shape at the part's root in the patch's own frame
  (`deform.slang`'s keep passes `blade.xz`), and the keep's order is the hand-off's, so the kept
  parts stay a nested set. An edge is thinned for `handoff_thinned` and never at rest for
  `field_rests`, though its code may be 0. The card of a ring-0 pair keeps the free turn (G257), so
  its square is not the one the shape was fit to: it drops the bit and thins evenly to the shape's
  mean over the square.

Nothing is cooked again: the patches are the same bytes and `k_sward_version` stays 10. What moves
is the placement (an edge cell's class, its turn, its code and its bit) and the band word's layout.

### What holds it

MSVC, 2026-12-06: a field painted full west of a line climbing 0.6 m east a metre north and bare
east of it, on a mask of whole metres (`sward_tests.cpp`): of the 101 cells the line crosses, 103
cells are edges (the nine points see crossings the corners miss), and the drawn density's mean
distance from the paint over them, 16 x 16 a cell, is 0.108 where the cells' mean paint drawn
evenly is 0.197; with `fit_edge`'s call taken out there are no edges and it is 0.198, and the case
fails. Most of what is left is the feather's: that mask's ramp is a metre wide, the shape's half a
metre, the walked meadow's mask half a metre. On the card (`handoff_tests.cpp`) the patch's pixels
left and right of the picture's middle are 210 and 173 at an even code 15, 96 and 253 laid along
its +x, and 288 and 66 laid and turned half a turn, read whole and streamed alike (the same counts
on the baseline tier). The two C++ forms are held to the bit: `gfx::handoff_density_at` is
`scene_gen::edge_share` at every code over a 32 x 32 of the square. **The shader's form is held by
direction only**: the device case asks which half of the picture keeps more, not the line's place
or its feather, so a slip in `scene.slang`'s arithmetic that leaves the kept side where it is would
pass it. Two pins moved, the whole read's and the inner ring's of the forms' graded fixture, whose
words wrap from 255 to a few tens between points: those wraps are hard edges now, drawn from class
d (`sward_forms_tests.cpp`); the far ring's did not, since ring 1 never reads the nine points. The
pins hash a placement's byte but not its turn, so the quarter turn `fit_edge` chooses is held by the
edge case's distance alone.

**Three compilers** (2026-12-07): both moved pins are reproduced by Clang 18 (`linux-clang-debug`)
and GCC 13 (`linux-gcc-release`) at `bef536160`, as on MSVC; that commit widens the edge case's
helper axes by hand, which Clang's and GCC's `-Wdouble-promotion` asked for, and MSVC builds it
and passes `flora` at the branch's tip (`msvc-debug`, 891 s beside other rows' builds). In
`msvc-minimal` the renderer's five `handoff_tests.cpp` cases that need no flora pass on the device,
the edge's C++ forms among them.

### What it costs

The walked short sod (`g257-habit`, the walker's held path, a still camera) at the owner's
settings (3840 x 2160, `--raster rt --shadows rt`, the bounce with its guide and memory,
accumulation, micromaps, `renderer.flora.motion=true`, `--terrain-far 0`, 15 h, the zones in the
record), 2026-12-07 05:59 to 06:22: three interleaved pairs, both sides copied-out incremental
release links (the base `861545f98`, the branch's engine code), one `--ddc` root and one material
pack, each flight 300 frames three times in one process, medians and p95 over the 900, the board's
power over those frames only. Upper bounds: other rows' builds and a Linux container ran beside
them (the CPU 21 to 71 % busy at each start, 18 to 23 GB free physical), and each flight had the
card to itself under the machine's lock.

| ms (median / p95) | pair 1 | pair 2 | pair 3 |
|---|---|---|---|
| GPU span, base | 15.15 / 16.39 | 14.99 / 16.80 | 15.06 / 16.70 |
| GPU span, G278 | 15.85 / 16.62 | 15.45 / 17.22 | 15.44 / 17.27 |
| CPU, base | 0.543 / 0.748 | 0.549 / 0.635 | 0.548 / 0.646 |
| CPU, G278 | 0.564 / 0.825 | 0.557 / 0.707 | 0.544 / 1.155 |
| clusters' structures (`clas`), base / G278 | 4.30 / 4.60 | 4.31 / 4.60 | 4.31 / 4.60 |
| bottom level (`blas`), base / G278 | 0.55 / 0.58 | 0.55 / 0.58 | 0.55 / 0.58 |
| the pool's pass (`deform`), base / G278 | 0.26 / 0.29 | 0.24 / 0.27 | 0.24 / 0.27 |
| cull, base / G278 | 0.065 / 0.066 | 0.065 / 0.066 | 0.065 / 0.066 |
| resolve, base / G278 | 4.69 / 4.92 | 4.68 / 4.71 | 4.74 / 4.70 |
| the bounce's trace, base / G278 | 0.70 / 0.96 | 0.70 / 0.70 | 0.70 / 0.70 |
| board W (median), base / G278 | 432 / 430 | 434 / 433 | 431 / 433 |

**The edge costs about 0.4 ms of GPU span a frame on the walked meadow, all of it in the ray
tracing structures' builds**: pairs 2 and 3, the bounce at one level on both sides, read +0.46 and
+0.38 against a spread of 0.16 across the base's three flights and 0.01 across the branch's two at
that level; pair 1's +0.70 carries the
bounce's other level on its G278 side (0.96 against 0.70) and its resolve with it, and is not read
as the edge's. The cluster structures take +0.29 to +0.30, the bottom level +0.03, the pool's pass
+0.03; the cull, the resolve (pairs 2 and 3) and the board's watts show no difference. The count
says why: the after side places 5,818 field instances where the base placed 5,740 and its frame
names 1,986,056 pairs in the tail where the base named 1,938,734 (+2.4 %), since a cell whose
centre reads bare draws when one of its nine points does, and an edge cell draws the class at its
densest point. The parts its line drops are still in the cut, drawn at no area, which is G277's
question. The frame's CPU side (medians +0.021, +0.008 and -0.004 ms, signs mixed) and the ring's
update (14.9 to 15.3 us a frame, both sides) show no difference. **Not measured**: the placement's and the tile build's time (the nine points a ring-0
cell now reads, and `fit_edge`'s 4,096 evaluations on each cell the span test passes); the report
carries neither, and the walker stands still, so tiles are built at the load alone.

**Owed** (2026-12-07): the owner's walk along the trail's edge, from the standing view, from above
and on the blob under the birches (the three poses' after pictures are flown); a ring-0 card laying
the edge (G279); the square and feather declared by the patch (G280). G277 was not reached.

The design that replaces the coded line with brushed shapes and a block of shares a cell (G308,
2026-12-18, nothing built): [the sward painted by brush](sward-brush-paint.md).

## A step between two covers

G282, 2026-12-07 (batch 88). At batch 87's look after the merge the walked meadow's blob under the
birches (a disc painted 42 of 255 inside a field painted full, on the half-metre mask) showed bare
soil in wedges about a cell wide at its border, two on each side from a standing eye ten metres
off, where batch 86's binaries drew an even thin cover. The trail's edge, where the paint falls to
nothing, was right.

### The cause, on the cells

`sward_tests.cpp`'s case "a step between two covers keeps the thinner one under the edge (G282)"
lays the blob as the meadow paints it (17 x 17 points of a half-metre mask at 42, the disc's
corners cut four, three, two and one points deep, inside a field at 255, over the meadow's four
classes) and prints, for each of the 36 cells its border crosses, the nine points and every patch
the cell places with its class, even or edge, code and quarter turn. One sward entry, one patch a
cell: the second candidate the row named (two entries' lines fit apart over one cell) is not it.
**Every border cell spanned 0.835 of the full class, so every one was a G278 edge drawn from the
full class at its densest point, and the shape keeps nothing past its line.** Along the disc's
straight sides the line fell at place 1 of 8 (code 17), which kept 0.19 of the class even at the
blob's side of the cell, over its 0.165; at the eight corner cells a diagonal line crosses
(nine points `255 255 42 / 255 42 42 / 42 42 42`, code 28, the line at the square's middle) the
blob's half of the cell was drawn at none: those are the wedges. Sampled 16 x 16 a cell, 840 of the
border cells' 9,216 samples drew less than the blob's paint less one step of its class's code, the
worst 0.165 under (all of it).

### The mend: the cover beneath the edge

The shape is one feathered line from a level to none, five bits, and the band's word has no bit
for a second level (`gfx::InstanceDesc` stays 96 bytes, and its band word is full). So the floor is
not coded in the edge: it is drawn as a patch of its own.

- **The edge lays the rise.** `fit_edge` (`sward_placement.cpp`) fits the shape to the paint less
  the cell's thinnest point of its nine, `(paint - thinnest) / class`, and rounds the amplitude
  between two thirds and whole from that rise, `(hi - thinnest) / class`. The span test and the
  class (the one at the cell's densest point) are G278's.
- **The cover beneath.** Where the thinnest point is above nothing the cell places a second
  near form after the edge's: the lowest class at or above that point, thinned to it by G272's
  share (rounded by stream 14 of the cell's hash), at the cell's centre on the cell's hashed
  quarter turn, with the cell's id; in the inner ring its card beside the edge's, on the edge's
  card's free turn. It is the patch a cell painted at that density draws, so the blob's own cells
  and the cover under its border are one field. A share under 1/62 places none.
- **A trail's edge is G278's to the bit.** Its far side reads 0 of 255, so the rise is the paint,
  every float of the fit is the one G278 computed (`v - 0` is `v`), and no cover is placed: the G278
  case asserts no cell of its trail places two patches, and its distances are unchanged (0.108
  laid, 0.197 even).

Nothing is cooked again (`k_sward_version` stays 10): the placement alone changes. The renderer,
the band word and the shaders are untouched.

### What holds it

MSVC, 2026-12-07: the case above with the mend, 0 of 9,216 samples under the floor, the worst
0.003 under the blob's paint (inside one step of the quarter class's code, the share's rounding);
the drawn density's mean distance from the paint 0.074 against the even share's 0.185 (0.043
before the mend, whose near sides were nearer and whose wedges were bare). Along the straight sides
an edge of the full class at two thirds or whole now stands over a quarter-class cover at code 10 or
11; at the diagonal corners the edge (code 12 or 29) over the same cover; a cell with a single blob
point at a corner no longer fits the shape (its rise is not a line) and draws the full class
evenly, a corner of an eighth of a cell drawn full (G283). **The dense side dithers by the edge's
amplitude**: the blob's border cells rise 0.835 of the full class over the cover, and the code has
two amplitudes, so `unit` rounds each cell to two thirds or whole (about half each) and the full
field's side of the cell draws 0.83 or 1.17 of the class (the edge's 0.667 or 1 over the cover's
0.165) where its paint is 1: the mean over cells is the paint, a step of 17 % either way from cell
to cell along the border, where G278 drew that side whole. A trail's edge rises the whole class and
is not touched. The case holds the floor and the mean distance and not this, counted
on [the border's page](sward-step-border.md) (G284). Of the 36 border cells, 24 are an edge over a cover and 12
the single-corner cells drawn whole. The same case tiles the inner ring too (added at the row's
reading, 2026-12-08): its near forms are the whole read's, and each of the 24 covers has its card
after the near forms, at its own share and on its edge's card's free turn. With the cover's line taken out (the second
patch not placed) the case fails: 1,405 samples under the floor, the worst 0.165 (the corner cells'
blob halves bare), the straight sides' far side 0.04 under, and the mean distance 0.129. Two pins of the forms' graded fixture moved, both its
wraps (its words fall from 255 to a few tens between points, not to bare ground): the whole read
of four classes now draws a beneath 28 of its 34 edges and its edges from b and c, where G278 drew
them from d, and the four forms' inner ring has no edge left and is back at G272's pin. The far
ring's pin did not move. Both moved pins and the new case are reproduced by Clang 18
(`linux-clang-debug`) and GCC 13 (`linux-gcc-release`), `flora` passing whole on each
(2026-12-08).

**What the pictures show** (2026-12-07, 22:40 to 22:56: the walked short sod, `g257-habit`, at the
owner's settings and 15 h, the three poses of batch 87's look, 150 frames each, batch 87's gated
binary against this change's, one `--ddc` root and one material pack). From the blob's stand
(-18, 1.7, -2) facing (-18, 0.2, -12) the gated binary draws four bare wedges of soil at the
disc's cut corners, two a side; this change draws the blob an even thin cover out to its outline,
and 0.22 % of the picture's pixels differ by more than 24 of 255, every one in the blob's band.
From the trail's standing view (6, 1.7, 8) the trail's edge is unchanged: 578 pixels (0.01 %)
differ, all at the far blob under the birches. From above (20, 5, -15) no pixel differs by more
than 24.

**What it costs.** On the walked meadow from the walker's stand (the owner's settings at 3840 x
2160, 15 h, 300 frames three times in one process a flight, both sides copied-out release
binaries, one `--ddc` root and one material pack), 2026-12-07 23:57 to 2026-12-08 00:28: three
interleaved pairs, batch 87's gated binary against this change, each flight under the machine's
lock with other rows' builds, tests and flights queued beside it (the CPU 19 to 71 % busy at the
starts, 25 to 26 GB free physical). The cell grid places 60 more instances in that view (6,535 to
6,595: the covers beneath the blob's and the field's edges) and the frame names 0.46 % more
visible pairs (235,000 to 236,089). The GPU span's medians read 15.91, 15.83 and 15.88 ms before
and 16.10, 15.97 and 15.68 after, +0.19, +0.14 and -0.20 a pair: no difference past the spread,
an upper bound beside the others' work. The board drew 428 to 433 W on both sides (its busy
median over each flight). The bounce's level was not read (no zones in these records).

**Where the walked meadow's frame goes, a pass at a time** (G277's first question, 2026-12-08
00:45 and 00:48, not quiet: the CPU 68 to 70 % busy at the starts, 20 to 22 GB free physical,
other rows' work queued on the card's lock). One flight a side from the walker's stand with the
zones in the record (`renderer.frame.zones=true`), 900 frames each, medians, the bounce at one
level on both (`gi sample` 0.955): this change's binary then batch 87's gated one.

| ms (median) | G282 | batch 87 |
|---|---|---|
| GPU span | 16.73 | 16.83 |
| resolve | 5.137 | 5.137 |
| clusters' structures (`clas`) | 4.886 | 4.882 |
| primary rays (`trace`) | 2.349 | 2.329 |
| the bounce (`gi sample`, `gi fold`) | 0.955, 0.310 | 0.955, 0.294 |
| accumulation | 0.781 | 0.784 |
| bottom level (`blas`) | 0.580 | 0.578 |
| the pool and motion (`deform`, `motion pool`, `motion`) | 0.267, 0.253, 0.274 | 0.266, 0.253, 0.276 |
| top level, cull, records | 0.132, 0.064, 0.061 | 0.130, 0.064, 0.061 |
| board W (busy median) | 414 | 412 |

The cover beneath the edges moves no pass past a few hundredths. The clusters' structures are
the frame's second-largest term, 29 % of the span, built every frame for every visible cluster of
the pool's posed patches, the parts a share or an edge drops among them at zero area; how much of
the 4.9 ms is those parts is the question G277 asks next, and needs the cut's count of pairs whose
every part is dropped. A part's order is a hash of its root and the instance's seed
(`deform.slang`), so a cluster leaves the cut only where every part in it is dropped: an even share
`s` over a cluster's `k` parts does that with odds `(1 - s)^k`, an edge's far side for whole
clusters.
## The pairs the keep drops whole

G285, 2026-12-08: G277's next question, whether the cut should leave out the pairs whose every part
the keep drops before the cluster structures (`clas`, 4.89 of the walked meadow's 16.7 ms) are built.

**What the data says before any count.** `deform.slang` keeps a part where an order drawn from its
blade's hash (its root's bits and the instance's seed) is under the keep, so a pair could leave the
cut only where every part of its cluster is dropped. The walked meadow's full class (`d100-v0`) is
16,400 parts in 17,975 triangles and 53,829 vertices, 868 clusters over three levels (the
`build.json` the cook writes beside the class's patch, outside the tree), and a cluster holds at
most 64 vertices by default (`geometry::ClusterLodOptions::max_vertices`), about 3.3 a blade: some
19 parts a cluster at the finest level. That is inferred, not read: the file gives no clusters by
level, and if the coarser levels' clusters are more of the 868 than the few the 17,975 triangles
leave room for, the finest level's hold more parts each and the odds below fall further. An even share `s` drops such a cluster whole with odds `(1 - s)^19`: 10^-9 at the
blob's cover (codes 10 and 11, a share of 0.65 to 0.68), 0.54 at the thinnest share a code places
(1/31). So the pairs dropped whole are almost all of two kinds: an edge's far side, where the shape
is exactly zero a quarter metre short of its line (for a line across the patch's x axis, 0 to 0.69 of
the cell's square by the line's place, 0.28 on average over the eight places), and the near form's last metres before its band's end,
where the distance share runs to zero (about 1/20 of the band's pairs, beyond the whole clusters
the cull pass already drops by their sphere, `handoff_outside`). Neither is a large part of the
walked meadow's cut, whose edges are the trail's and the blob's borders.

**The line, said before the count**: the cut is worth building if those pairs are at least 3 % of
the cut (drawn pairs and shadow casters, the clusters `clas` builds), about 0.15 ms of `clas` at a
cost in proportion to the clusters built, and the test that finds them costs the cull pass under a
tenth of that. `clas` reads steady to 0.01 ms between flights (G278's 4.30, 4.31, 4.31), but the
frame's span spreads 0.16 ms between flights of one side: a cut under that is not seen in the frame
the owner walks, while its test runs on every thinned pair of every scene. The proportion is
4.89 ms over the clusters built, so 3 % of them is 0.147 ms. G278's record is not on that base: its
+2.4 % (1,938,734 to 1,986,056) counts the pairs the tail's placed instances name over every level,
the scene's pair table, not the cut, whose count it did not record; its +0.29 ms of `clas`, if the
proportion holds, is about 6 % more clusters built. So 3 % of the cut returns about half of what the
edge cost in time, and the line does not rest on the 2.4 %.

**The count, not taken.** It was to be taken by a build that is not committed: the cull pass runs
`deform.slang`'s keep over every vertex of a thinned pair's cluster (its part, its root, the
instance's seed, the order, the keep at the root's distance and place) and drops the pair when no
part is kept, or, in a second mode, drops an edge's pair whose rest sphere lies wholly on the zero
side; one binary flown on the walked meadow (`g257-habit`, the walker's stand, the owner's settings
at 3840 x 2160, 15 h, `--terrain-far 0`, the zones in the record) with each mode and without,
interleaved, and the record's `visible_pairs`, `shadow_casters` and `rt_built` with the `clas` zone
read side by side. It was not taken on 2026-12-08 because the machine had too little free memory
for a build. Until it is taken the reading above is a guess, not a finding, and no cut is built:
the guess is that the share is under the line, about 1 %, and it is not derived. Deriving it needs
the share of the cut's pairs that are edge cells' (the trail's and the blob's borders) and how they
split among the eight places and the two directions, the share in the near form's band, and the
share of thinned pairs at codes near 31; the count measures the sum directly.

The count (2026-12-11: 5.5 % of the cut, past the line of 3 %), the design of the cut it releases and its pairs a to c (13,030 pairs fewer; the span an upper bound): [the sward's pairs dropped whole](sward-pairs-dropped-whole.md).

## The card's coverage tile by tile (G248)

2026-12-16, roadmap G248 (found by G236's measure): on the hardware rasterizer and in the cascaded
maps the card form covers about 0.55 of what the near form does at the hand-off (0.91 to 0.96 on
the ray path, which samples the atlas at level 0), with its top edge 5 to 15 cm lower. Written on
2026-12-16 and first built on 2026-12-18 (MSVC, its CPU cases run; G236's device measure owed).

**Why.** The card atlas is one masked texture of 3 x 16 tiles (each bake group's two upright cards
and its level one), built as any mask is: every level's alpha scaled so the share of its filtered
surface at the cutoff stays level 0's ([texture: alpha-tested masks](../subsystems/texture.md#alpha-tested-masks)).
That holds the **atlas's** share. The upright tiles are thin blades seen from the side, whose
filtered alpha falls under the cutoff within a level or two; the level tiles are dense from above,
with a soft alpha a small scale grows. The scale that restores the sum is the smallest one that
reaches it, and the elastic tiles reach it first, so the level tiles gain the share the upright
ones lose, and a walker, who sees the upright cards, sees them thin. The ray path reads level 0,
where nothing was moved; the rasterizer reads the footprint's level (10 texels of a 128-texel tile
at the hand-off, level 3 or 4).

**The hand-worked case**, before any code (`alpha_mask_tests.cpp`, "an atlas held tile by tile"):
two 32-texel tiles, a ramp (alpha 255 - 8x: the elastic tile) and strands a texel wide every four
(a quarter covered: the thin tile). At level 1 the Mitchell kernel (weights 0.391, 0.128, -0.012,
-0.007 at a quarter to one and three quarters of a texel) leaves the ramp a ramp and turns the
strands into columns of 98 and 30, which pass nothing at 128. Held over the whole image (target
0.383), the ramp alone reaches 0.344 of the level at the scale 128/89, and the strands join only at
128/88 (seven eighths of 142 plus an eighth of 43 reaches 128; of 140 and 43 it is one short),
overshooting to 0.469: the nearer is 89's, so **the whole-image hold leaves the strands 0.047**
(3 samples of 64: the first column, 98 scaled to 140, passes two, the last at 143 one) and grows
the ramp from 0.516 to 0.656 (42 of 64), and the encoder's feedback passes keep it. Held tile by
tile the strands' target is their own 0.25, met at 128/88 (17 samples of 64 a row: 0.266). The
form passes its own case, so it was written. **The build read the hand's numbers exactly**
(2026-12-18, the case's own line): level 1 tile by tile, the ramp 0.515625 and the strands
0.265625; held over the whole image, the ramp 0.65625 and the strands 0.046875; and beside a full
tile, the empty tile's largest alpha at level 1 is 28 filtered over the whole image and 0 tile by
tile.

**The mend** (`TextureBuildOptions::coverage_tile`, [texture: an atlas of tiles](../subsystems/texture.md#an-atlas-of-tiles)):
each tile filtered from itself alone and held to its own level-0 share at every level where it is
two texels or more; the sward asks for it with `card_tile_coverage` (out of the recipe's key when
off), which gives the card atlas's colour record the card tile as its coverage tile and moves that
one record's key. The cards' triangles, the bake and every other record are the bytes they were;
`k_sward_version` does not move, since a recipe that does not ask builds what it built. **On by
default since G266** (the owner, 2026-12-18 and 2026-12-19): a recipe that names nothing now
carries `"card_tile_coverage":true` in its key, so every cooked sward's card atlas is rebuilt once,
under a new key, and a recipe that names it `false` keeps G248's atlas and its old key.

**What it leaves.** At the levels where a tile is one texel or less (level 7 of a 128-texel tile;
a card under a pixel and a half across at 4K) the whole image's hold applies as before; a tile of
uniform alpha (a thin card's level 4 or 5, where its strands have blurred together) holds all or
nothing at the cutoff and the hold takes the nearer, which is the limit the whole-image page
already states for a periodic mask. The bilinear tap at a tile's edge still reads its neighbour
across the seam (the card's UVs stop one texel inside the tile at level 0, which is a half texel
at level 1 and nothing below); per-tile filtering keeps the stored texels clean, not the tap.

**Measured by G236's case** (the card side of H2 on the hardware rasterizer and the maps, with the
recipe's `card_tile_coverage` on and off; the case's sward is built in the test, so the switch is
the test's): the coverage ratio and the top edge's drop, before and after. Not yet measured: on
2026-12-18 the case ran with the switch off and failed nothing, but its part gave up waiting for
the machine's GPU lock before the switch's run, so both figures are owed. Since G266 the case
holds the atlas tile by tile unless `ENGINE_SWARD_STEPS_CARD_TILE=0` names it off.

## The card's tone and the way it faces (G247, G266)

2026-12-16, roadmaps G247 and G266. The owner on G261's `short-sod-habit` (2026-12-04): past the
hand-off the field "looks very blocky and patchy at distance with the different colours based on
orientation"; G236's measure: the card is 2 to 3.5 L\* darker than the blades at noon and with a
low sun behind, lighter against it. Worked by hand before any code, from the bake and the resolve as
they are; nothing here is measured yet.

**What a card shades with.** `bake_level` stores in each texel the mean of its covered samples' face
normals, each first turned to the card's front, renormalized; the texture build renormalizes them
again down the chain. The card is one quad whose vertex normal is its plane's, and seen from its
back the resolve turns the whole shading normal to the eye (`dot(shading, geometric) < 0`). Far
off, then, an upright card shades as a sheet facing the eye along its own plane's normal, whatever
way the blades it stands for face, with whatever lean the bake kept along its plane.

**The near form's mean.** Blades upright and turned every way, two-sided, each seen on the face
toward the eye and weighted by its area toward it: with the sun at elevation e and Δ the angle
between the sun's and the eye's horizontal directions, the mean of the lit cosine is

  (1/4) cos e [(π - Δ) cos Δ + sin Δ] = (π/4) cos e φ(Δ),

φ Lambert's phase law, and the light through the blades (R164's transmittance share) takes
φ(π - Δ). It depends on the sun and the eye and **not on the patch's turn**: the blades are turned
every way in every patch.

**The card form's.** A patch bakes three cards (`sward.cpp`): two upright at a right angle, turned
ψ from the eye, and a level one at the blades' mid-height. With the sun at elevation e behind the
eye and the eye looking down at a depression δ, the uprights show their area A times cos δ |cos ψ|
and cos δ |sin ψ| lit by cos e |cos ψ| and cos e |sin ψ|, and the level card its footprint s²
times sin δ lit by sin e, so the sun's share of the patch's tone is

  [cos δ cos e + r sin δ sin e] / [cos δ (|cos ψ| + |sin ψ|) + r sin δ],   r = s² / A = s / h,

s the patch's side (a quarter of a metre: `group_side` is four a metre) and h the blades' height,
the coverages of the three taken equal. The uprights alone (r = 0) give cos e / (|cos ψ| + |sin ψ|):
cos e for a patch square to the eye and 0.707 cos e at 45 degrees, **a ratio of 1.41 by the turn
alone**, where the near form has none, and a mean over every turn of 0.794 cos e against the near
form's 0.785 cos e. The level card's term does not turn, so it lowers the ratio, which comes to
(1.414 cos δ + r sin δ) / (cos δ + r sin δ) whatever the sun. At G236's eye (1.7 m, H2 about 25 m
out, δ = 3.9 degrees) it is **1.31 on 5 cm turf** (G302's mown sod, r = 5), 1.35 at 10 cm and
1.38 at 20 cm: a contrast in the sun's share of 0.13 to 0.16 between a square cell and a diagonal
one, of the order of G257's 0.197 to 0.215 between neighbouring squares (a different measure, of
the whole pixel and not the sun's share). Against the near form's ratio of 1, the bound is what
the eye cannot see: about 1 L* at a turf's L* of 40 is a ratio of 1.08 if the sun's share were the
whole tone, and the level card reaches it only at r sin δ = 4.2, r = 61, a sward 4 mm high on
25 cm patches; at 1.31 the same reading is about 3.8 L*, the size of the darkening G247 was opened
for. So the level card does not save the card form: the turn stays in its tone. Free turns (G257's
cards) make a mosaic of it; quarter turns made it banding, which is why the free turn was added
(`sward_placement.cpp`). This is G266's first term, and by this count the largest; the field's
mean darkness that G236 measured is not explained by it, and is left to G236's case to separate
(below).

**Why G247's form fails the check.** A baked normal rides its card: whatever part of it lies across
the vertical axis turns with the patch, so every baked normal with a horizontal part keeps the turn
in the tone, and one with none makes the card a level sheet, whose lit cosine is sin e and has no Δ
at all (and whose up part the back-face turn flips to down wherever the stored normal keeps any
part along the plane's normal, which 8-bit and BC5 rounding leave). No baked normal is the near
form's mean under the three suns of G236's case, so G247 as its line words it is not written.

**The form that passes.** The near form's law itself, as a shading law of the card's material: the
foliage response's share of normals that are not the sheet's (R164's `spread`, today a sphere's)
taken about the instance's up axis instead, (π/4) |l_h| [φ(Δ) + share φ(π - Δ)], l_h the light's
part across that axis. It is the near form's mean by construction and owes nothing to the card's
plane. The sphere that exists would take the turn out with no shader change (the card material's
foliage byte), but its mean is the wrong canopy's: (2/3) φ(α), α the angle between the sun and the
eye, gives 0.657 with a 10 degree sun behind the eye where the upright blades give 0.773 (-15 %),
0.406 against 0.393 with a 60 degree sun behind (+3 %), and 0.212 against 0.125 with a 60 degree
sun to the side (+70 %). The upright law is a term of `brdf.slang` beside the sphere's, mirrored in
`brdf_reference.h`, given its axis by the resolve, the traced hit's shading and the path tracer,
chosen by a bit of the card's material and compiled out where no material of the scene has it
(`k_scene_foliage` already gates every foliage line). It changes files the resolve includes, so it
is a change of its own, measured on G236's case at the three suns against these numbers.

**G266's other terms**, each to be switched alone on G236's case and on the owner's view: the
variants of a density class differing in tone (draw one variant), the density classes changing by
whole cells (G257, at the card level), and the card's coverage on each tile (G248, written above
as `card_tile_coverage`, on by default since G266; G236's case takes `ENGINE_SWARD_STEPS_CARD_TILE=0` for the atlas before it). G302's look at
mown turf (2026-12-16: ryegrass at 5 cm and 16,384 blades a square metre, a visible line where the
far form starts and a woven pattern of rows on the hill past it) is the case the mend is judged on,
with a meadow of several patches beside it, since one repeated patch makes the rows plainer.

## The card's law (G305)

2026-12-22, roadmaps G305 and G247. Built in `msvc-debug`, its cases with no device green; the
step drawn on a graphics card on 2026-12-23 (the measure, below): **the law takes the patch's turn
out and shrinks the step, and does not close it but under the maps with a low sun behind.** One card
drawn is its summed blades to 1 of 255 on the mesh path (the end of this section). Owed: the same on
the vertex path, the cost and the looks.
The form the section above asks for: behind `renderer.sward.card_law`,
**off** by default, a pixel of a sward's card is shaded as the mean of the blades the card stands for, whatever way its plane or its baked normal
faces, so its tone does not turn with its patch. Off, no pipeline carries the constant and no load
keeps a record for it: the frame is today's.

**What is known.** Radiative transfer through leaves does not shade a leaf layer as a surface: it
averages one leaf's scattering over the leaves' normals, each weighted by its projection toward the
eye and toward the light (the cross-sections as Wang and others 2018 define them). A canopy model
writes what a canopy sends the eye at the first scattering as that average, over the inclinations
too, times the chance that a point is both lit and seen (Zeng and others 2018). So the law here is,
in those terms, **the single scattering of a deep canopy with every leaf the eye sees taken as
lit**: blade shading blade is the shadow term's, and light scattered twice is left out. For leaves
of one inclination Verhoef 1984 is believed to hold closed forms of the two diffuse means, by an
excerpt of its abstract; it was **not opened**, and nothing read prints them. A leaf in such models
is a bi-Lambertian sheet, with a specular term where the angles ask for one (Privette and others
1994, the introduction). A lawn is an erectophile canopy, its leaves steep (Sandmeier and others 1998,
the abstract, [grass kinds](grass-kinds.md)).

| Source | What it is here for | How far read |
|---|---|---|
| Liu, Baret, Abichou, Manceau, Andrieu, Weiss and Martre 2021, *Plant Physiology* 186(2), 977–997, doi:10.1093/plphys/kiab113 | an upper wheat canopy's inclinations and χ; one inclination against the spread | its own text |
| the same | the projection of leaves of one inclination (eq. 6, 7), given as Goudriaan's (1988, not opened); the ellipsoid's k and mean (eq. 12, 13, 17), given as Campbell's | secondary |
| Majasalmi and Bright 2019, *Geosci. Model Dev.* 12, 3923–3938, doi:10.5194/gmd-12-3923-2019; Li and Fang 2025, *Earth Syst. Sci. Data* 17, 1347–1366, doi:10.5194/essd-17-1347-2025 | measured grasses' and grasslands' inclinations; a grass leaf's optics (the first) | their own text |
| Zhou, Guo, Geng, Zhu, Cao and Tian 2014, *Remote Sensing* 6(8), 7632–7659, doi:10.3390/rs6087632 | a cereal blade's reflectance and transmittance; what is seen as lit and shaded leaf and soil | its own text |
| CLM 5.0 Technical Note, "Surface Albedos", table 2.3.1 (Lawrence and others, NCAR) | a live and a dead grass blade's reflectance and transmittance | its own text |
| Zeng, Xu, Yin, Wu, Hu, Yan, Yang, Song and Li 2018, *Remote Sensing* 10(10), 1508, doi:10.3390/rs10101508; Xie, Lin, Zhang, Fan, Bian, Li and Du 2025, *Remote Sensing* 17(21), 3553, doi:10.3390/rs17213553 | single scattering, the lit and seen share; that more than one scattering is small in the visible (the second) | their own text |
| Wang, Nemani, Hashimoto, Ganguly, Huang, Knyazikhin, Myneni and Bala 2018, *Remote Sensing* 10(11), 1805, doi:10.3390/rs10111805 | the average over the leaves' normals | its own text, in part; the works it is credited to, Ross 1981 and Shultis and Myneni 1988 (doi:10.1016/0022-4073(88)90079-9), not opened |
| Bréon and others 2002, *J. Geophys. Res.* 107(D16), doi:10.1029/2001JD001094 | the hot spot's width | the abstract; Kuusk's factor by way of Zeng and others, his chapter (1991) not opened |
| Privette, Myneni, Tucker and Emery 1994, *Remote Sensing of Environment* 48, 89–105 | the leaf as a bi-Lambertian sheet with a specular term | the introduction, once; the text could not be reached again |
| Campbell 1986, *Agric. For. Meteorol.* 36(4), 317–321, doi:10.1016/0168-1923(86)90010-9; 1990, 49(3), 173–176, doi:10.1016/0168-1923(90)90030-A | the ellipsoidal spread, [the canopy law](grass-shadows-g249.md)'s | not opened; the constants as Liu and others print them |
| Verhoef 1984, *Remote Sensing of Environment* 16(2), 125–141, doi:10.1016/0034-4257(84)90057-9 | believed to hold the two diffuse means | **not opened**, and its functions found printed nowhere that could be read |

No code was copied. The one number taken from a source is χ, which the canopy law had already.

**The means, worked here.** A leaf's normal is n = u a + w (t cos φ + s sin φ), a the patch's up
axis, t across it toward the eye, u = 0.292 and w = 0.956. Then n·v = u v_a + w v_t cos φ, which
changes sign at φ = ±β_v, cos β_v = −u v_a / (w v_t), and n·l the same about the light's azimuth Δ
with β_l; take both directions on the axis' one side (else the light's faces change places). What
the eye sees of the leaves is A = ∫|n·v| dφ = 4 (u v_a β_v + √(w² v_t² − u² v_a²)) − 2π u v_a, and
the mean normal it sees is (π w² v_t t + 2π u² v_a a) / A. The product (n·v)(n·l) over the whole
turn is π T1, T1 = 2 u² v_a l_a + w² v_t l_t cos Δ. It is negative where one of the two arcs
(−β_v, β_v) and (Δ − β_l, Δ + β_l) holds the leaf and the other does not: 2m of the turn, m = Δ
held between |β_v − β_l|, where one arc lies in the other, and π − |β_v + β_l − π|, where they
part or close the circle. Carried out, that part is m T1 − T2, so the light through the leaves is
(T2 − m T1) / A and the light on the face seen, the rest, ((π − m) T1 + T2) / A, with

  T2 = sin m [2 r_v r_l + w² v_t l_t cos(least) cos(greatest)],

r the larger of a direction's two parts (u v_a and w v_t) and the least and the greatest those of
Δ and m's two limits. Upright leaves (u = 0) have half circles for arcs and m = Δ: the near form's
mean of the section above, (π/4) cos e φ(Δ) and φ(π − Δ). **A is 2π times the published projection
of one inclination** (Liu and others' eq. 6 and 7). That identity is this page's own check:
arccos(−x) = π/2 + arcsin x turns the one into the other, and by arithmetic over 7,921 pairs of
elevation and inclination the two part by 2e-15 at most.

**The spread, worked here.** The canopy law's k is the projection of an ellipsoid of revolution's
surface, its axes in the ratio χ. The area of that surface by the inclination t of its normal goes
as sin t / (cos² t + χ² sin² t)², the density of blades the law is held against. At χ = 0.5 its own
projection straight up is 0.2925 where the canopy law's fit gives 0.2921.

**The law.** The leaves stand for one canopy with G250's gap law, so no number is new: their
normals' part along the patch's up axis is that law's own projection straight up, k(90°) =
0.292 at `k_canopy_chi` 0.5, every azimuth alike, each leaf two-sided and seen on the face toward
the eye. **That is an inclination of 73 degrees, and it is not the canopy's mean**: it is the one
inclination whose projection straight up is the whole spread's. The mean is 70.0 degrees by the
published fit, 9.65 (3 + χ)^−1.65, and 72.1 by the density above. Then

- **the diffuse means are exact**: of the light's cosine on the face the eye sees (reflected, by the
  material's own albedo and Fresnel, which reads the light and the eye alone) and on the other
  (through the blade, by the material's transmittance share). At 90 degrees they are the two
  functions above, (π/4) cos e φ(Δ) and φ(π − Δ), over the leaves' projection;
- **the lobe is taken at six azimuths** from the eye's own, so it too never reads the patch's turn.
  Against the converged mean over suns, azimuths and eyes it is 1.5 % of the lit tone off on
  average and 36 % at worst, on an opaque card with a sun 5 degrees up nearly ahead, where the tone
  is close to nothing; four azimuths were 4.2 % on average and eight 0.9 %. The lobe is 12 % of the
  tone on average and up to half of it, so it could not be left out;
- **the ambient is taken over the faces the eye sees**, by their mean normal: exact for a
  hemisphere linear in the normal. The scene's cache is read along that mean's direction;
- the roughness is the blades' own (the spread of the baked normals widens it for a card drawn as a
  plane, and here would count the same spread twice), and the material's `spread` is not read.

`sward_card.slang` holds it, over `brdf.slang`'s own terms and with none of them changed;
`domain/gfx/sward_card.h` is its geometry on the CPU and `sward_card_reference.h` sums the leaves one
by one in double over `brdf_reference.h`'s `eval`. It is a file of its own because it is a law
of an axis and a distribution, where `brdf.slang` is a law of a normal. By arithmetic beside the
source, the closed form is the leaves' sum to 5e-9 in double, and to 6e-8 in f32.

**Against the near form**, blades of the whole spread (the reference's `near_form_direct`), the
sun's share in luminance, law over blades, at the green (0.055, 0.12, 0.035) and roughness 0.7, by
arithmetic beside the source. The opaque blade is what a sward has by default; the other is one
under `renderer.sward.transmission`, off by default. The green is within about 0.01 a channel of a
wheat leaf's (Zhou and others 2014), and the share 0.8 lies between a land model's 0.45 for grass
(CLM 5.0) and the 0.9 to 1.1 of wheat and rice leaves (Zhou and others). Eyes of 3.9 and 12.5
degrees are the sward's own, 1.7 m and 10 m up; "round" is the sun's azimuth from behind the eye.

| Sun | Eye down | Opaque | Transmittance share 0.8 |
|---|---|---:|---:|
| 60°, behind | 3.9° / 12.5° | 0.993 / 0.964 | 0.969 / 0.949 |
| 10°, behind | 3.9° / 12.5° | 1.041 / 1.051 | the same |
| 10°, to the side | 3.9° / 12.5° | 0.985 / 1.006 | 0.997 / 1.013 |
| 10°, ahead | 3.9° / 12.5° | nothing against nothing | 1.006 / 1.000 |
| 60°, 45° round | 3.9° / 12.5° | 0.966 / 0.941 | 0.950 / 0.934 |
| **60°, to the side** | 3.9° / 12.5° | **0.894 / 0.864** | 0.913 / 0.902 |
| 60°, 135° round | 3.9° / 12.5° | 0.650 / 0.613 | 0.892 / 0.885 |
| 60°, ahead | 3.9° / 12.5° | 0.168 / 0.174 | 0.866 / 0.859 |
| 60°, behind | 22° / 45° | 0.938 / 0.907 | 0.930 / 0.907 |
| 60°, to the side | 22° / 45° | 0.833 / 0.769 | 0.886 / 0.833 |
| 60° | straight down | 0.667 | 0.709 |

**By this arithmetic, of the sun's share alone, it meets the section's bound of about 1 L\* only for
the sward's own eyes, with the sun behind the eye or low** (the cards as drawn do not, but for one
line of six, the maps with a low sun behind: the measure, below): there it is within 5.2 % of the
sun's share. **With a high sun to the side it is
11 and 14 % dark** on opaque blades at those eyes, 2.1 and 2.7 L* at a turf's 40 if the sun's share
were the whole tone, and 9 and 10 % on transmitting ones: past the bound, and of the size of the
darkening G247 was opened for. Beyond the side the opaque ratio falls further, but of little light:
135 degrees round the blades' share of the sun is a fifth of what it is with the sun behind, and
with the sun ahead a tenth. An eye high over the field is worse served: at 45 degrees down and a
side sun, 23 % dark opaque and 17 % transmitting; straight down, 33 % and 29 %. The turn's own
ratio, 1.31 to 1.41, is 1 by construction at every sun and eye.

**Where it is weak**, three things apart from each other:

- **One inclination.** Straight down the mean lit cosine of the leaves seen goes as the spread's
  mean of cos² over its mean of cos: the flatter blades are both seen more and lit more, and one
  inclination matched on the mean of cos cannot carry the other. That is the darkness above, a limit
  of the single inclination and no failure of single scattering: published models average over the
  inclinations (Zeng and others 2018), and for the light a canopy intercepts, not for what it sends
  an eye, Liu and others 2021 find a single inclination's error largest at a high sun on an erect
  canopy. Two classes are G317's.
- **Shaded leaves and the floor.** The law takes every leaf the eye sees as lit. With the view's gaps
  and the sun's independent, the lit share of a deep canopy of these leaves is 0.96 and 0.87 for the
  sward's two eyes under a 60 degree sun, 0.72 and 0.44 under a 10 degree one, and 0.42 straight
  down at 60 (worked here from the projection above). That share is the card's shadow term's to
  give, which asks one ray or one map lookup of a plane; **what that makes of a card is not
  measured**, and with the sun nearly behind the eye the truth lies nearer all lit (the hot spot: the
  low-sun rows stand 6.1 and 2.5 degrees from it, and the measured half-width is mostly 1 to 2,
  Bréon and others 2002, the abstract; G318).
- **More than one scattering** is not in it. In the visible it is small beside the first (Xie and
  others 2025), and the ambient stands in for it.

**What the one inclination stands for.** χ = 0.5 is an elongated wheat canopy's, measured at the flag
leaf over five cultivars, mean inclinations 65 to 73 degrees; the same wheat younger and shorter
had χ 1.14 to 2.07 and 38 to 53 degrees (Liu and others 2021, their own text). Measured grasses
stand at about 67 degrees on average (Majasalmi and Bright 2019), and grassland with its forbs at 47
in a mapped mean (Li and Fang 2025). So the law's leaves are a tall, erect grass's. **No source
read shows a mown turf's inclination**: that a lawn is as steep is an assumption here, and the one
young cereal measured says it may be flatter. An inclination a kind is G316's.

**What tells a card.** Nothing new is stored. A pixel is a card's where its instance is of the field
kind (`k_instance_untraced` and `k_instance_shadow_rest`), its triangle has a corner whose section 41
record is not the neutral one, and its material has a normal map: a modelled blade has its own
normals and none, and a card's map is the picture of the blades it stands for. It is what the
asset declares, never which generator made it; an asset of modelled blades that carries both the
records and a normal map would be taken for a card. The records are G245's, loaded when either
switch is on. No cooked byte, atlas or coverage moves, and no version steps.

**What is not told.** A card the test misses is drawn as today, silently. A scene streamed
in pages has its records in them (G313). Not told is a card

- under `renderer.flora.caster_policy=false`, which gives no instance the field kind's flags;
- of a copy the far offering makes of a mesh (`far_offered.cpp`), whose records it clears;
- whose vertices lie past the records' stream, as the world tiles' arena does;
- of a container cooked without section 41.

**What off still carries.** The switch off sets no constant and the driver folds the law out, but the
build has one more tunable and a larger SPIR-V in every module that includes the resolve: its
sixteen, `gi_update`, `resolve_classify` and `resolve_half_sun`. By how much is not measured, and
that the off pipelines draw what they drew is the pinned frames' to say.

**What does not read it**: a traced hit's shading (a reflection, the bounce, refraction) and the
reference path tracer, as with G245's shade; a field-kind instance is masked from those rays unless
its caster is asked for. Under the sun pass the ray leaves from the side the pass chose for the
plane. A card under the law asks the sun and every light, whichever side of its plane they are
on, and is left out of the backlit tier's estimate: rays a plane facing away did not ask. That and
the arithmetic are its cost: **resolve on the walked meadow at 3840 x 2160, native, off / on:
`____` / `____` ms** (owed).

**What it does not close.** The cards carry no straw: their records have a neutral hue and no age,
so where a kind has dead blades and `renderer.sward.vertex_shade` draws them (off by default) the near form's mean stands above the cards' by about 0.6, 2.0 and
4.7 L* at a dead share of 0.03, 0.1 and 0.25. The mend is in the cook (a card's record carrying its
kind's mean age), which moves cooked bytes, and is G312's.

**The measure**: `sward_steps_tests.cpp`'s case of the card's law, a line a sun and tier. Its two
strips of square and of diagonal patches stand 13.75 degrees off the walk, so their uprights' ratio
with the law off is 1.14 with the sun behind, not the 1.41 of patches straight ahead. Whether the
step H2 closes is not asserted: the line `CARD STEP` prints it signed. The case's suns are behind
the eye or ahead, never to the side. The patches' spread is read on a fourth strip, a row of eight
turned patches 8 m out: at 25 m a patch's card holds about 56 pixels on the ray path and 15 under
the maps at 1,080 rows, under the hundred a patch's own mean asks.

Taken on 2026-12-23 at commit `044fbd755`, `msvc-debug`, an RTX 5090, 1920 x 1080. The graphics
card was otherwise idle and the machine was not quiet; these are lightnesses of a picture and no
times. The H2 columns give the L* of the mean colour of the turned strip's own pixels, near form ->
cards, and in brackets the step, cards less near form, so a negative one is a card too dark. The
spread is the standard deviation of the L* of each patch's mean colour, over all eight in every line.
ΔE is the ΔE*ab between the two forms' mean colours, each over its own pixels; square − diagonal is the
cards' alone, the two strips at 25 m.

| Configuration | H2 L* off | H2 L* on | ΔE off / on | square − diagonal L*, off / on | patches' spread L*, off / on |
|---|---|---|---|---|---|
| traced, 60° | 24.4794 -> 21.1916 (-3.28786) | 24.4794 -> 21.819 (-2.66046) | 3.43058 / 3.28387 | -0.530346 / 0.0943829 | 2.4625 / 0.123963 |
| traced, 10° behind | 25.9866 -> 20.155 (-5.83156) | 25.9866 -> 24.5519 (-1.43463) | 6.49204 / 2.14903 | 1.37791 / 0.104594 | 1.35272 / 0.283384 |
| traced, 10° ahead | 18.5162 -> 23.9575 (5.44134) | 18.5162 -> 15.5134 (-3.00273) | 6.44561 / 3.07126 | -9.99437 / 0.0668947 | 3.77663 / 0.063016 |
| maps, 60° | 24.0906 -> 21.8475 (-2.24303) | 24.0906 -> 22.273 (-1.81752) | 2.24764 / 2.0894 | 0.66451 / 0.152592 | 2.01343 / 0.162039 |
| maps, 10° behind | 25.4784 -> 21.3099 (-4.16845) | 25.4784 -> 25.4918 (0.0134309) | 4.45257 / 0.392457 | 1.79787 / 0.0871898 | 1.42587 / 0.271781 |
| maps, 10° ahead | 18.4865 -> 21.3469 (2.8604) | 18.4865 -> 16.6366 (-1.84988) | 3.22617 / 1.87416 | -8.53297 / 0.0199218 | 2.47704 / 0.0403311 |

**The turn is gone and the step is not.** Under the law the square and the diagonal strips agree, and
the turned patches with each other, at every sun on both tiers. The step is smaller in every line, but
only the maps with a low sun behind come within the bound of about 1 L*; the other five leave the
cards dark, and with the sun ahead the step changes sign, from too light to too dark. **Why it
stays open is not known**, and the case cannot say. What would tell is the resolve's own figures on
a drawn card, the sun, its shadow and the ambient each apart, and a look. None of it is straw: a
blade's age is drawn only under `renderer.sward.vertex_shade`, which the case leaves off, so its near
form is of one tone. With the law off and the sun behind the eye the square strip is the lighter, as the 1.14
says, but not on the ray path at 60°, where it is the darker by 0.530346; that is not explained.

The cases with no device (`sward_card_tests.cpp`) hold the f32 form to the summed leaves, the tone to
a patch turned by any angle, the law to 6 % of the blades with the sun behind the eye or low ahead,
and the energy to the leaves'; the side, the high eye and the rest of that table are printed
(`CARD WEAK`) and held to nothing. `sway_forms_load_tests.cpp` holds the records' load under this
switch alone; `shading_tests.cpp` holds a drawn card to 2 of 255 of the summed blades, and a pixel
that is no card's to today's bytes.

**One drawn card against its blades**, `shading_tests.cpp`'s "material resolve: a sward card takes
the mean of its blades": on 2026-12-23, `msvc-debug`, an RTX 5090 (tier `rt-cluster`), mesh path, the
worst is **1 of 255 against a tolerance of 2**. So the open step is not a fault in how the resolve
shades one card from its own blades. It says no more than that: the blades summed are the law's own
leaves, all of one inclination, on a test square with no atlas and no shadow, so whether they stand for the near form's
blades is not in it, and the step's cause is still not known. The vertex path's figure is owed.
Against blades of the whole spread of inclinations the canopy law stands for (χ 0.5, a deep canopy,
every leaf lit), `sward_card_tests.cpp` prints the law's luminance over their sum, on the CPU,
`msvc-debug`, 2026-12-23, from an eye 3.9 degrees down with the sun 60 degrees up: 0.992804 opaque
and 0.969099 transmitting (share 0.8) with the sun behind the eye, 0.966428 and 0.949869 with it 45
degrees round. So there the law is at most about 5 % dark of that spread, which is itself a model and
not the near form's modelled blades: whether it stands for those is not shown, and is G329's to measure.
