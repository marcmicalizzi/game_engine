# Eleven grasses of the open country, their numbers and their stands (G240)

Roadmap G240, 2026-12-22: read and written as text, **not built, cooked or looked at yet**. Every
measured value owed to the first build is marked `G240_PIN_OWED`.

[Grass for a whole world](grass-kinds.md#the-other-kinds) (G235) read nine kinds of grassland and named
twelve grasses the sward could not draw by name. This page takes each to a row of the profile table
(`k_profiles`, `domain/flora/src/sward.cpp`) and a recipe
([`content/test-scenes/grass-kinds/`](../../content/test-scenes/grass-kinds/README.md)), with the source of every
number, the range it gave and the value chosen in it. **Eleven of the twelve are grounded**: ten new
profiles, and timothy, which had one. **Tussock cottongrass is owed**: no source read gives its leaf's
length in centimetres ([below](#what-was-not-read)), so it has no profile rather than an invented one.

## What a row holds

The solve reads four numbers of a profile: a leaf's length and width, each a range it draws from.
G240 adds six it does **not** read yet, each because a named row will:

| Field | What it is | Who reads it | No source read |
|---|---|---|---|
| `culm_min_m`, `culm_max_m` | a flowering culm's height | G241, to stand a head on | 0 |
| `head_min_m`, `head_max_m` | the seed head's length | G241 | 0 |
| `flower_first_month`, `flower_last_month` | 1 to 12, the northern hemisphere's; a first month alone where the source gave no end | G241, to stand the heads by `day_of_year`; G242, the year | 0 |

**What stays on this page and is no field**: how the shoots stand, the leaf's form and its colour past
summer, in the tables below. The recipe already says how a stand spreads, no row yet draws a folded or a
rolled blade, and a colour in words cannot be drawn: G242 needs a reflectance. A field nothing reads
drifts, so the row that needs one adds it.

The six are C++ and not schema: a profile is the table's own, a recipe names one by its species, and
nothing on disk holds a profile. So `engine.flora.Sward` keeps its version and `k_sward_version` does
not move.

**Why no patch that existed moves.** A profile is found by its name (`sward_profile`, the first row that
matches) and its place in the table is written nowhere: a recipe, a cook's key and a provenance hold
the species' string. The ten rows stand after the fifteen, but an insertion between two would have been
as safe. What holds it: `sward_tests.cpp`'s family pins, its container pins and its ground pins (ryegrass,
mat-grass and bent among them), `determinism_tests.cpp`'s, the lawn recipes' triangle counts in
`sward_mix_tests.cpp`, and `sward_kinds_tests.cpp`, which compares the fifteen rows' numbers one by one.

## The numbers

"FEIS" is the US Forest Service's Fire Effects Information System and "Kew" is GrassBase, both as
G235 read them and as [its page](grass-kinds.md#the-other-kinds) cites them; the rest were read on
2026-12-22, Hitchcock on 2026-12-23, and are [listed](#the-sources). A flora's range is the species', over its whole country, and
not a stand's. A figure in brackets is the flora's outlier and is not chosen.

| Profile | Leaf length: read | Chosen | Leaf width: read | Chosen |
|---|---|---|---|---|
| `false_oatgrass` | 10–40 cm (NZPCN; Kew); 5–32 (Go Botany) | 10–40 cm | 4–10 mm (NZPCN; Kew); flat, 5–10 (Hitchcock 1951); 1–10; 4–8 (Gleason and Cronquist) | 4–10 mm |
| `timothy` | the row it had ([grass sward](grass-sward.md#sources-and-chosen-bounds)) | 4–20 cm | the row it had | 3–9 mm |
| `big_bluestem` | 5–50 cm (Flora of North America, FNA; Go Botany) | 5–50 cm | (2)5–10 mm (FNA); 2–10 (Go Botany) | 2–10 mm |
| `little_bluestem` | 9–45 cm (Go Botany); 20–36 (FEIS); to 25 (Minnesota Wildflowers) | 9–45 cm | 1.5–9 mm (Go Botany); about 6 (Minnesota Wildflowers) | 1.5–9 mm |
| `indiangrass` | 5–60 cm (South Dakota State); 10–70 (FNA) | 5–60 cm | **3–12 mm** (South Dakota State), to 12 (Minnesota Wildflowers); **1–4** (FNA; Go Botany) | 3–12 mm |
| `switchgrass` | 10–60 cm (Go Botany); 20–50 (FEIS); 18–51 (Minnesota Wildflowers) | 10–60 cm | 2–15 mm (Go Botany); to 15 (FEIS); 6–13 (Minnesota Wildflowers) | 2–15 mm |
| `marram` | 20–60 cm (Kew); green leaves 44.4 ± 8.1 cm in summer and 51.5 ± 8.9 in winter (Kosmalla and others 2025) | 20–60 cm | 2–6 mm laid flat (Kew); **rolled, 1.69 ± 0.22 mm across in summer and 1.57 ± 0.20 in winter** (Kosmalla and others) | 1.4–1.9 mm |
| `bluebunch_wheatgrass` | means of 17.0, 12.5 and 12.6 cm in three gardens (St. Clair and others 2013) | 12.5–17 cm | 2–4 mm (Gleason and Cronquist); garden means 3.9–5.8 mm (St. Clair and others); 1.6 (Utah State) | 2–4 mm |
| `idaho_fescue` | (5)8–25(35) cm (Aiken and others) | 8–25 cm | 0.35–0.6 mm folded, as it usually is; 1–3 mm where it lies flat (Aiken and others) | 0.35–0.6 mm |
| `reed_canarygrass` | 10–30 cm (Go Botany); to 30 (Utah State) | 10–30 cm | 5–20 mm (Go Botany); 5–25 (FEIS); 13–25 (Utah State) | 5–20 mm |
| `pennsylvania_sedge` | 10–45 cm (FEIS); to 61 at maturity (Minnesota Wildflowers) | 10–45 cm | 0.5–3 mm (Go Botany's key; its page's 0.5–3.6); 1–3 (Minnesota Wildflowers) | 0.5–3 mm |

Five choices need a word.

- **Timothy's leaf stays shorter than one source has it.** FEIS gives 7.6–33 cm where its row says 4–20.
  The row draws patches that exist, and moving it would move their bytes, so it gains facts only.
- **Indiangrass's width is two answers.** The Flora of North America and Go Botany say 1–4 mm; South Dakota
  State's flora and Minnesota Wildflowers, both writing about prairie stands, say up to 12 mm. The
  wide one is taken with the length of the source that gives both, because the row is for a prairie. At
  1–4 mm it would be drawn 3.2 times its width instead of 1.07.
- **Marram is drawn rolled.** Its blade is 2–6 mm laid flat and stands as a stiff tube, so what an eye
  sees is the tube's diameter, measured by caliper on cut leaves at a third of their length. The bounds
  are the summer mean and a deviation over it and the winter mean and one under it, rounded.
- **Bluebunch wheatgrass's length is a range of three gardens' means**, not of leaves, so it is narrower
  than the species', and the leaf measured was a representative upper one, not a basal one. No flora read
  gives a length. Its width is the flora's; the garden plants ran wider, one garden at 5.8 mm.
- **Pennsylvania sedge is a sedge.** Its leaf is V-shaped in section and drawn as a grass's ribbon.

| Profile | Stands as | Leaf | Culm | Head | In flower | Shoots a m² | Past summer |
|---|---|---|---|---|---|---|---|
| `false_oatgrass` | loose tufts | flat | 50–180 cm (Go Botany; Kew) | open panicle, 7–36 cm (Go Botany) | May to September (the Wildlife Trusts) | — | the stem browns after flowering |
| `timothy` | tufts (FEIS) | — | 51–102 cm (FEIS) | spike-like panicle, about 15 cm (FEIS) | June to September (FEIS) | — | — |
| `big_bluestem` | sod, bunches on dry ground (FEIS) | flat | 0.9–3.6 m (FEIS) | 2 to 6 racemes from one point, 5–11 cm (FNA) | July to September | — | "steel gray to wine red" (FEIS) |
| `little_bluestem` | tufts | flat or folded | 0.5–2 m (FEIS) | single racemes, 3.5–5 cm (FNA); 2–8 (Go Botany) | August to September (FEIS) | — | "purplish- or reddish-brown" (FEIS), into winter |
| `indiangrass` | distinct bunches (FEIS) | mostly flat | 0.5–2.4 m (FNA) | golden panicle, 20–75 cm (FNA); 15–30 (South Dakota State) | July to September (FEIS); August to October (South Dakota State) | — | — |
| `switchgrass` | sod in lowland, bunch in upland (FEIS) | flat | 1.5–2.1 m (FEIS) | open panicle, 15–46 cm (FEIS); 10–55 (Go Botany) | July to August (FEIS) | — | stands all winter |
| `marram` | tufts on long rhizomes (Kew) | rolled | 50–120 cm (Kew) | dense panicle, 7–22 cm (Kew) | not read | 493 ± 218 in summer, 446 ± 210 in winter (Kosmalla and others) | — |
| `bluebunch_wheatgrass` | tufts | flat to loosely rolled | 30–100 cm (FEIS) | spike, 7–18 cm (Gleason and Cronquist) | heads from day 129–145, flowers day 141–165 (St. Clair and others): May to June | — | dry by early September (FEIS) |
| `idaho_fescue` | dense tufts | folded | 30–100 cm (Aiken and others; FEIS) | narrow panicle, (5)7–12(20) cm (Aiken and others) | from mid-June (FEIS) | — | dry by late September (FEIS) |
| `reed_canarygrass` | sod | flat | 0.6–2 m (FEIS) | dense panicle, 5–30 cm (FEIS) | from June (Utah State) | 520–1,180 (FEIS) | straw |
| `pennsylvania_sedge` | sod of small clumps | folded | 10–45 cm (Go Botany) | the pollen spike, 0.8–2.4 cm (Go Botany) | mid-April to mid-May (FEIS, southern Ontario) | — | — |

`tillers_min_m2` is marram's winter mean and `tillers_max_m2` its summer one: two means and not the
spread, which is nearly half of either. Zero elsewhere means no field count was read.

## The floor, and what it does to the fine ones

The owner's leaf floor stands (G302, [the rule](sward-leaf-floor.md#the-owners-decision-8-mm)): a drawn
leaf is 8 mm at its mean, 5 mm in a sward under 10 cm. **This is where the research and the budget were
traded**: a species finer than its floor is drawn at the floor, one leaf in (floor / mean) at that many
times its width, so the leaf area and the cover from above hold and the fineness is lost. Every
recipe here stands over 10 cm and names no floor, so all are drawn to 8 mm.

| Profile | Mean width | Drawn wider at 8 mm | At 5 mm |
|---|---|---|---|
| `reed_canarygrass` | 12.5 mm | 1 | 1 |
| `switchgrass` | 8.5 mm | 1 | 1 |
| `indiangrass` | 7.5 mm | 1.07 | 1 |
| `false_oatgrass` | 7 mm | 1.14 | 1 |
| `big_bluestem`, `timothy` | 6 mm | 1.33 | 1 |
| `little_bluestem` | 5.25 mm | 1.52 | 1 |
| `bluebunch_wheatgrass` | 3 mm | 2.67 | 1.67 |
| `pennsylvania_sedge` | 1.75 mm | 4.57 | 2.86 |
| `marram` | 1.65 mm | 4.85 | 3.03 |
| `idaho_fescue` | 0.475 mm | 16.8 | 10.5 |

Idaho fescue, marram and the sedge lose the most: three plants a person knows by their fineness are
drawn with a leaf as wide as big bluestem's.

**Why these three stand at 8 mm and not at 5.** The owner kept 5 mm for "cases where we want very fine
grass", and these are fine. But of the uncut grasses the owner compared at both floors on 2026-12-16,
red fescue (0.75 mm, drawn 10.7 times its width) and wavy hair-grass (0.55 mm, 14.5 times) were taken
at 8 mm ([the rule](sward-leaf-floor.md#the-rule-8-mm-5-mm-where-the-sward-is-short)), and Idaho fescue is
as fine as the second. So the recipes follow what was chosen for their like. That was turf of 16,384
leaves a square metre; these stands are thinner and tufted, where a single leaf shows more, so the choice
is **open** until the three are seen at both floors. `tools/sward-showcase.ps1 -Kinds -LeafFloorMm 5`
cooks the other side, and a recipe takes it by naming `leaf_floor_mm: 5`. Worked by hand, a square metre:

| Profile | Leaves at 8 mm | At 5 mm | Triangles at most at 8 mm | At 5 mm |
|---|---|---|---|---|
| `idaho_fescue` | 487 | 779 | 1,070 | 1,654 |
| `marram` | 211 | 338 | 1,784 | 2,800 |
| `pennsylvania_sedge` | 224 | 359 | 1,888 | 2,968 |

## The recipes

A profile says what a leaf is; a recipe says how a stand is sampled, and most of a recipe is **chosen**.
What a source fixes is marked (r).

| Recipe | Layout | Leaves solved a m² | Drawn | Triangles at most, all rungs |
|---|---|---|---|---|
| `false_oatgrass` | loose tufts, half gathered | 768 | 672 | 5,472 |
| `timothy` | tufts, half gathered | 768 | 576 | 4,704 |
| `big_bluestem` | a sod | 1,024 | 768 | 6,240 |
| `little_bluestem` | crowns 15 cm across (r: 10–25), 33 cm apart (r: 13–25 cm of bare ground between) | 576 | 378 | 3,120 |
| `indiangrass` | bunches, mostly gathered | 512 | 480 | 3,936 |
| `switchgrass` | between sod and bunch | 512 | 512 | 4,192 |
| `marram` | about two leaves a shoot at the summer count of shoots (r: 493), the most a ribbon sward solves; Kosmalla and others advise modelling four, and say it is not validated; length 36–56 cm (r: the measured mean and about a deviation each side) | 1,024 | 211 | 1,784 |
| `bluebunch_wheatgrass` | crowns 9 cm across (r: 7.0–10.4), 33 cm apart (chosen) | 576 | 216 | 1,824 |
| `idaho_fescue` | crowns 8 cm across and 25 cm apart (chosen); slivers, 512 to a tuft; mean leaf 20 cm (r: the tuft 15–25 cm high) | 8,192 | 487 | 1,070 |
| `reed_canarygrass` | a sod | 768 | 768 | 6,240 |
| `pennsylvania_sedge` | small clumps | 1,024 | 224 | 1,888 |

The drawn count is worked by hand: of n solved leaves one is kept in w, the widening, which is
floor((n - 1) / w) + 1. A ribbon is five triangles near and three on the coarse rung, a sliver one and
one, and the cards six for each of the patch's sixteen bake groups that holds a leaf. The case
`sward kinds: each recipe draws the leaves the page works by hand` holds the counts, and one pin over
the eleven patches (`G240_PIN_OWED`) their bytes.

## The heights: drawn, and in life

**These stands are shorter than the plants, and that is a trade, not a reading.** Every leaf of a sward
rises from the ground, so a stand is no taller than its longest leaf, and lower where the leaves lean.
False oat-grass, the bluestems, Indiangrass, switchgrass and reed canary grass carry leaves up their
culms. A culm is triangles and a part of its own, and is G241's; until then these are basal foliage at
its true size.

| Profile | Leaves drawn, base to tip | Foliage in life | Flowering culm in life |
|---|---|---|---|
| `false_oatgrass` | 22–40 cm | not read | 50–180 cm |
| `timothy` | 12–20 cm | not read | 51–102 cm |
| `big_bluestem` | 28–50 cm | 75–90 cm by midsummer (FEIS) | 90–360 cm |
| `little_bluestem` | 23–45 cm | 51 cm on wet ground, 8–13 on dry (FEIS) | 50–200 cm |
| `indiangrass` | 27–60 cm | not read | 50–240 cm |
| `switchgrass` | 30–60 cm | 90–150 cm (FEIS) | 150–210 cm |
| `marram` | 36–56 cm | not read | 50–120 cm |
| `bluebunch_wheatgrass` | 13–17 cm | not read | 30–100 cm |
| `idaho_fescue` | 15–25 cm | the tuft 15–25 cm (FEIS) | 30–100 cm |
| `reed_canarygrass` | 18–30 cm | not read | 60–200 cm |
| `pennsylvania_sedge` | 17–38 cm | not read | 10–45 cm |

Big bluestem's longest leaf is about six tenths of its foliage's height in life and a seventh of its
tallest culm; switchgrass's is about half and two sevenths. A scene that wants a tall prairie waits for G241; one that wants a young
or grazed one has it. Crowns stand on the jittered lattice; the corner pattern (G299) is a cook's
choice and not named here.

## What a stand costs

Nothing for a scene that names none of them: ten rows of a table are read by a linear search at a cook
and never by a frame, and nothing in the renderer knows a species. A stand costs its patch, stored once
whatever the number of its instances. `engine-content info` reports what a container brings
(`cost.geometry_bytes`, and `cost.texture_bytes` for its card's chains), and `tools/sward-showcase.ps1`
writes both beside each stand's triangles in `showcase.json`. The acceleration structures a ray-traced
frame builds are the frame's and not counted here.

| Recipe | Triangles | Geometry bytes | Texture bytes |
|---|---|---|---|
| each of the eleven | `G240_PIN_OWED` | `G240_PIN_OWED` | `G240_PIN_OWED` |

## The pictures owed to the owner's eye

`tools/sward-showcase.ps1 -Kinds -Capture` cooks each recipe as an 8 m stand and captures it near and as
cards from three eyes; it also writes `row.scene.json`, a 20 m stand of each side by side, with
`row.camera.json`, a marker before each. The same run with `-LeafFloorMm 5` into a second folder is the
other side for the fine three (Idaho fescue, marram, the sedge). The questions: does each read as its
species beside its neighbours, and which floor do the three keep.

`ENGINE_SWARD_LONG_CASES=1` now also holds eight of these species to G302's bounds (the leaf area within
3 %, the cover from above within 0.03) on turf of 16,384 leaves a square metre. That is **not measured**:
`G240_PIN_OWED`.

## What was not read

- **Tussock cottongrass's leaf length.** Its width (0.5–1.2 mm), its tussocks (5–80 cm high, 1.25 to over
  11.25 a m²) and its heads are on [G235's page](grass-kinds.md#the-other-kinds). The floras read give the
  stem leaf's blade, a centimetre at most, and not the basal leaf's; Minnesota Wildflowers gives the
  vegetative leaf against the stem and no figure; Parker and others 2017 (*Eriophorum vaginatum* ecotypes)
  give lengths in figures only. The data sets behind such figures were not opened and their licences not
  read.
- **Shoots a square metre of the prairie grasses.** A summary of Cuomo, Anderson and Young 1998 (*Journal
  of Range Management* 51) gives counts for big bluestem, Indiangrass and switchgrass, but it is a second
  hand under a non-commercial licence and the paper itself was a PDF not opened. No count is taken.
- **The spacing of bluebunch and Idaho fescue plants, a measured count of leaves a shoot
  for any of the eleven, and marram's months of flower.** The recipes' choices say so.
- **False oat-grass's leaf length in a source whose terms permit reuse.** None was found. Its 10–40 cm is
  a fact cited from copyrighted texts (NZPCN, Kew).

## The sources

Floras and reviews give facts; a fact is taken and cited, and no table, picture or text of theirs is
copied. Where a page states a licence it is named; the others state copyright in their text and pictures.
No number here comes from code or from a data file.

| Source | Read | Licence stated |
|---|---|---|
| Go Botany, Native Plant Trust, gobotany.nativeplanttrust.org: *Arrhenatherum elatius*, *Andropogon gerardii*, *Schizachyrium scoparium*, *Sorghastrum nutans*, *Panicum virgatum*, *Phalaris arundinacea*, *Carex pensylvanica*, *Eriophorum vaginatum* | the species pages | all rights reserved |
| Hitchcock, revised by Chase, 1951, *Manual of the Grasses of the United States*, 2nd ed., USDA Misc. Publ. 200, archive.org/details/manualofgrasseso200hitc_0: *Arrhenatherum elatius*, p. 305 | the entry, on 2026-12-23 | a US government publication; the item's rights line says its contributor, the National Agricultural Library, believes it is not in copyright |
| New Zealand Plant Conservation Network, *Arrhenatherum elatius* subsp. *elatius*, nzpcn.org.nz | the species page | copyright, terms of use not read: a fact cited from a copyrighted text |
| Gleason and Cronquist 1991, *Manual of Vascular Plants of Northeastern United States and Adjacent Canada*, through the New York Botanical Garden's World Flora pages: *Arrhenatherum elatius*, *Pseudoroegneria spicata* | the treatments | none stated on the page |
| Aiken, Dallwitz, McJannet and Consaul, 1996 onwards, *Festuca of North America*, delta-intkey.com: *F. idahoensis* | the description | none stated; asks to be cited, and advises against comparing species from its descriptions, which is not done here |
| St. Clair and others 2013, *Evolutionary Applications* 6:933–948 | the text and tables | the Creative Commons Attribution 2.5 deed, "which does not permit commercial exploitation" in the article's own words, though that deed does. Only the means cited here were taken: bluebunch wheatgrass's leaf length rests on them alone |
| Kosmalla and others 2025, *Earth Surface Dynamics* 13:791–825 | the text, in part | CC BY 4.0 |
| South Dakota State University, *Sorghastrum nutans*, openprairie.sdstate.edu/nativeplant/112 | the page | none stated on the page |
| Minnesota Wildflowers, minnesotawildflowers.info: little and big bluestem, Indian grass, switchgrass, Pennsylvania sedge, tussock cottongrass | the species pages | copyright |
| Utah State University Extension, extension.usu.edu/rangeplants: bluebunch wheatgrass, reed canarygrass | the pages | copyright, terms of use not read |
| The Wildlife Trusts, wildlifetrusts.org: false oat-grass | the page | none stated on the page |
| FEIS, Kew GrassBase, Flora of North America | as G235 read them, [there](grass-kinds.md#the-other-kinds) | — |
