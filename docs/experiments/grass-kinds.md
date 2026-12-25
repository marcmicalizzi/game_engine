# Grass for a whole world: the kinds, what the sward lacks, mown turf, and the plan (G235)

**Row** G235, 2026-11-28 (batch 79). **The owner's words**: "we need a lot of work on grasses. the city
will end up calling for dense mowed lawns at some point, but we need better grass and more variety of
grass across the board for targeting AAA quality too ... and good LOD levels for them too that aren't
jarring." **What this page is**: the grounding and the plan the grass work is built from. Nothing here
was built or run on a device. The levels' hand-off mechanics are G236's (measured and mended the same
night on a branch of its own, so its roadmap row is not on this one yet); their **requirements** are this page's ("The levels' requirements", below). **Lands on**
[flora](../subsystems/flora.md#grass-sward-g90) (the sward), [grass-sward.md](grass-sward.md) (the
sward's own grounding, which this page extends and does not repeat).

The page keeps four things apart: what the tree draws today (from the code and the pages), what the
sources say (each marked), what that means for the engine (the reading, which is a recommendation), and
the plan (roadmap rows G237 to G246).

**How the sources were read.** Web reading only, through the fetch and search tools, nothing saved; the
row's three research legs (mown turf; the other kinds of grassland; rendering and canopy optics) and the
row's own reads. Every number is marked: **read** (the source's own text, fetched), **abstract** (its
abstract only), **excerpt** (a search engine's excerpt of the named page, not fetched: a lead to check,
not a reading), **memory** (stated without a source read tonight; few, and never used as if read), or
**chosen** (a design value, with why). Many primaries could not be read (refused, over the fetch's size
limit, or behind a bot wall); each is listed under "Not read" with what it would have given. Numbers in
this page come from the text of floras, extension pages and papers, not from code or datasets, so no
licence governs them. Where code is named, its licence is named beside it (GodotGrass, MIT); the AMD
GPUOpen article's appendix code states none (the page carries only AMD's copyright line), so its
figures are not taken (section 3). Where a dataset or code is named as a next step its licence is to be
read first.

## 1. What the tree draws today

From `domain/flora/src/sward.cpp` (the profile table, the blade material), `domain/flora/schemas/flora.schema`
(`Sward`), `domain/flora/src/kit.h` (the parts that transmit), the recipes in `content/test-scenes/meadow/`,
and the pages named in each row.

### The forms and their budgets

| What | Profile (species, leaf length × width, source) | Blades a m² | Triangles a m² (near + coarse + card) | Shape | Where measured |
|---|---|---|---|---|---|
| default patch | perennial ryegrass, 3–20 cm × 2–6 mm (Kew) | 256 | 1,280 + 768 + ≤ 96 (2,400 cap) | ribbon, 3 segments near (5 triangles), 2 coarse (3), taper shoulder kept | flora.md |
| `dense` | tall fescue, 5–70 cm × 3–13 mm (FEIS) | 1,024 | 5,120 + 3,072 + ≤ 96 = 8,288 | as above, growth 0.45–1 | grass-sward.md, v5 table |
| `dense-low` | tall fescue | 384 | 2,400 all rungs | 2 segments | v5 table |
| `tall` | tall fescue, growth from 0.8 | 768 | 6,240 | crowns of 8 shoots, clumpiness 0.6 | v5 table |
| `mown` | perennial ryegrass, cut at 5 cm, no variation | 1,024 | 10,096 | flat cut end (one triangle) | v5 table; modelled LAI 0.27 |
| `grazed` | perennial ryegrass, cut 8 cm ± 50 % | 768 | 7,186 | uneven cut | v5 table; LAI 0.30 |
| `trodden` | perennial ryegrass, cut 3.5 cm, density 0.5 | 192 | 1,976 | | v5 table; LAI 0.03 |
| `clumps` | cocksfoot, 10–45 cm × 2–14 mm (Kew) | 192 | 1,578 | crowns of 2.5 cm radius | v5 table |
| tall sod (G137) | red fescue, 3–40 cm × 0.5–1 mm (Kew) | 768 | 3,840 near | dispersed shoots | grass-sward.md, G137 |
| tall tussock | tufted hair-grass, 10–60 cm × 2–5 mm (Kew) | 640 | 3,200 near | crowns 0.5 m apart, 5 cm raised base, 30 % turf between | G137 |
| short sod | bent, 2–15 cm × 1–4 mm (Flora of China) | 1,024 | 3,072 near (2 segments) | | G137 |
| short tussock | mat-grass, 4–30 cm × 0.5–1 mm (Kew) | 512 | 2,560 + 1,536 + 96 = 4,192 | crowns 0.25 m apart | grass-sward.md, G141 stage 4 |
| the grass tuft (G75) | tufted hair-grass, 0.45 m, 4 mm | 120 a tuft | 1,080 a tuft (fescue tuft 630) | every blade a part, posed on the CPU | understory.md |
| meadow drift (G167) | thirteen herbs, sedge, rush, dwarf shrub | — | 264–3,144 a drift, 640 a m² near at the cap | a field-kind herb | meadow-community.md |

Ten profiles exist (`k_profiles`): tall fescue, perennial ryegrass, timothy, cocksfoot, wood melick,
wavy hair-grass, bent, red fescue, tufted hair-grass, mat-grass, each a leaf length and width range from
a flora, two with field tiller counts (ryegrass 5,815–7,414 a m², tall fescue 3,080–3,093, Praat 1995)
and a seed-head word that nothing builds. **There is no lawn species** (no Kentucky bluegrass, no
creeping bentgrass, no chewings or hard fescue, no annual bluegrass, no warm-season grass) and **no grass
of a prairie, a dune, a steppe or a tundra**.

### What varies, what does not, and the light

| Aspect | Today | From |
|---|---|---|
| Patch to patch | yaw, a jitter of a quarter cell, a tilt to the ground up to 15°, one of up to 16 variants, the density class (four, interpolated by hash), the form by the stature rule (wetness, slope, shade, a 20 m mosaic, a 3 m band) | flora.md, "Grass sward" and G137–G139 |
| Blade to blade | length inside the growth range, direction, horizontal curvature 0.15–0.55 (outer leaves 0.9–1.25), ±0.2 rad twist, droop to 0.65 for outer leaves, cut height ± variation | grass-sward.md |
| **Colour** | **one material a kind**: the blade is `k_sward_leaf_albedo` (0.055, 0.12, 0.035) linear at roughness 0.7, for every profile, every season, wet or dry. Section 41 stores per-vertex ao, thickness, hue and age, and **no shader reads it** (no `systems/` or `gfx` source names it; R95's open item): grass-sward.md's "AO (base 0.35 to tip 1), thickness (0.5), hue (0.4–0.6) ... and dry share (0.1) are uncalibrated appearance inputs", and none reaches the picture. G245 (2026-12-22) reads the occlusion, hue and age behind `renderer.sward.vertex_shade`, off (section 10) | sward.cpp, grass-sward.md |
| Colour by site or season | none for grass ("wetness-dependent colour is not implemented", flora.md; G168 open); the meadow's forbs flower by `day_of_year` (G167) | flora.md |
| Ground | one bake per scene from one form: the floor (thatch, moss, soil) under the undrawn canopy's leaves near, the canopy's far colour past `detail_far_m`, at one stated 10° of elevation | flora.md, G141 |
| **Light through a blade** | **none**. A blade's material is `"blade"`, which `kit.h`'s table of parts that transmit (`leaf`, `frond`, `needles`) does not name, so a back-lit blade does not glow; the meadow's herbs' leaves do (0.8 of what they reflect). Since G237 the blades transmit 0.8 at the load behind `renderer.sward.transmission`, off by default (section 7) | kit.h, flora.md "Foliage optics" |
| Shadow | never traced as a caster, the nearest cascade only, at rest (R95, R110): under `--shadows rt` "the sward is lit and shadowless by design ... a uniformly lit mat" (grass-shadows-2026-10-31.md); it receives other casters' shadows | renderer.md, "The caster policy" |
| Motion | the field kind: lean and flutter about the root from four plane gust waves (a 1.4 m honami at 1.8 m/s, a 57 m sweep at 4.5 m/s, flutter 1.26 Hz), a walker's push with no history; the card sways in its patch's phases; the far ground is still ("far-ground wind sheen remain future work") | renderer.md, "The field kind" |
| Levels | near blades, coarse ribbons, cards (16 bake groups a m², three orthogonal cards each, 128 px), handed over by distance from the eye over `[21, 29)` m (`renderer.flora.sward_near_m` 25, `sward_fade_m` 8) for **every** sward entry alike; the card ring to about 64 m; then the ground | renderer.md, "The hand-off by distance" |
| Seed heads, culms | none ("Seed-head habits are recorded; reproductive geometry is not yet built") | grass-sward.md |
| Lawn on a mesh | none: the sward grows on a terrain's masks only (G229, the Toronto proof of concept's G-T40) | roadmap G229 |

**The sentences on the pages that already admit a gap**: "uncalibrated appearance inputs" (grass-sward.md,
the blade's AO, thickness, hue, dry share); "Main's resolve does not yet read the hue bytes"; "the far
handover is visibly discontinuous"; "an obvious card-to-ground boundary ... a failed visual acceptance
item"; "Card forms still flatten the canopy from elevated angles"; "Mown/grazed outputs ... remain sparse
as standalone lawn geometry (modeled LAI approximately 0.27/0.30)"; "A dense short-grass surface needs
further representation work"; "flat paint" past the edge (G136's coverage section); the drawn swards
"carry 1 to 2 % of a measured sward's leaf area" (flora.md, G141); "the grass is still thin blades in
visible rows over a flat floor; from 50 m the flowers vanish into one olive tint ... the light is flat"
(meadow-community.md, G167's pictures).

## 2. The botany a world needs

### Mown turf (the city's lawns first)

Status words as above. Inches converted at 25.4 mm.

**The species and their mixes.**

| Quantity | Value | Source | Status |
|---|---|---|---|
| A southern Ontario sunny lawn mix | about 60 % Kentucky bluegrass, 20 % perennial ryegrass, 20 % red fescue (basis not stated) | City of Guelph, "Water smart lawn care", [guelph.ca](https://guelph.ca/?p=16339) | read |
| The same in shade | about 20 / 20 / 60 % fine fescues | same | read |
| Ontario's provincial mix, heavy or medium soil | 60–75 % Kentucky bluegrass, 15–25 % fine fescue, 10–20 % perennial ryegrass; fine fescue 40–50 % on light soil | OMAFRA, "Lawn establishment", [ontario.ca](https://www.ontario.ca/page/lawn-establishment) | excerpt (403) |
| Pennsylvania sunny lawn mixes, by weight | bluegrass 100 %; bluegrass 80–90 % + ryegrass 10–20 %; bluegrass 40–60 % + fine fescue 30–40 % + ryegrass 10–20 %; turf-type tall fescue 100 % | Landschoot, Penn State Extension, ["Turfgrass seed and seed mixtures"](https://extension.psu.edu/turfgrass-seed-and-seed-mixtures) | read |
| Shade mixes | fine fescue 40–50 % + bluegrass 40–50 % + ryegrass 10–20 %; heavy shade fine fescue alone; wet shade *Poa trivialis* | same | read |
| Golf | greens creeping bentgrass alone; tees and fairways bentgrass or ryegrass | same | read |
| Sports fields | bluegrass, ryegrass, or bluegrass 80–90 % + ryegrass 10–20 %; *Poa annua* "becoming a common problem in athletic fields" | same; Reicher and others, [UNL](https://turf.unl.edu/turf-advice/turf-fact-sheets-nebguides/management-grass-athletic-fields-nebraska-north-central) | read |
| Growth habit | Kentucky bluegrass and creeping red fescue rhizomatous; creeping bentgrass stoloniferous; perennial ryegrass, tall fescue, chewings and hard fescue bunch-type | NC State TurfFiles; Penn State, ["Managing thatch in lawns"](https://extension.psu.edu/managing-thatch-in-lawns) | read |
| Warm-season lawns | bermudagrass, zoysia, St. Augustine ("warm, humid areas", cold its limit), centipede, buffalograss (Great Plains native) | [NC State TurfFiles](https://www.turffiles.ncsu.edu/grasses/st-augustinegrass) | read |

**Leaf width** (NC State TurfFiles species pages, read): Kentucky bluegrass 2–4 mm, "medium to fine",
"dark green"; perennial ryegrass 2–5 mm; creeping bentgrass 2–5 mm, "fine-textured"; fine fescues "some
of the most fine-textured" (no figure there; red fescue's 0.5–1 mm is Kew's, already in the profile
table); bermudagrass 1.5–3 mm; zoysia about 2–4 mm, stiff; centipede 2.5–5 mm, "light-green";
St. Augustine 4–10 mm, "the coarsest"; buffalograss 1–3 mm, bluish grey. Tall fescue's 3–13 mm (FEIS) is
in the profile table. Kentucky bluegrass leaves "about 3 to 4 inches" (76–102 mm) long in late spring
and summer unmown, a new leaf every 10 days in spring and 22 in summer, each green 10–12 days (Duble,
Texas A&M AgriLife, [Kentucky bluegrass](https://www.plantanswers.com/turf/publications/bluegrass.html),
read). Leaves a tiller in a mown lawn: **not read** (the 1978 *Agronomy Journal* study of 62 bluegrass
cultivars measured leaf number; not reachable).

**Mowing heights by use.**

| Use | Height | Source | Status |
|---|---|---|---|
| Bowling green | 2–14 mm, cover ≥ 95 % | City of Edinburgh landscape standards | excerpt |
| Golf putting green | at or below 3.2 mm | USGA | excerpt (403) |
| Creeping bentgrass, its optimum | 3–13 mm (Penn State: 4.8–19 mm) | Reicher, Purdue, ["Turf 101: optimum mowing heights"](https://turf.purdue.edu/turf-101-optimum-mowing-heights-for-turf/); [Penn State species](https://extension.psu.edu/turfgrass-species-for-pennsylvania) | read |
| Cricket square, outfield | 10–20 mm; outfield 10–25 mm by tier | GMA performance quality standards | excerpt |
| Golf fairway | 10–25 mm, "generally" 13 mm | USGA | excerpt |
| Football pitch (Premier League) | ≤ 27 mm, one height over the pitch | Premier League pitch standards 2025 | excerpt |
| Athletic field (north-central US) | 32–64 mm, the same all year | UNL | read |
| Home lawn, bluegrass, ryegrass, fine fescue | 51–89 mm optimum (Purdue); 51–76 mm (K-State) | Purdue; [K-State, "Mowing"](https://www.k-state.edu/turf/resources/lawn-problem-solver/maintenance/mowing/) | read |
| Tall fescue lawn | 76–102 mm | Purdue | read |
| Guelph's advice | set at 75 mm, mow when it reaches 110 mm | City of Guelph | read |
| A city park (Brampton, Ontario) | about 75 mm ("3 to 4" inches in its FAQ); high-profile parks cut 24 times a season, parkland and boulevards 14 (May to October), ditches 6 | [City of Brampton](https://www.brampton.ca/EN/residents/parks/Pages/Park-Grass-and-Weed-Maintenance.aspx) | read |
| Golf rough | step cut 25–32 mm; rough 51–76 mm | USGA | excerpt |
| Toronto's bylaw for private land | turfgrass to be cut past 20 cm (a 2021 staff report; adoption not confirmed) | City of Toronto, Chapter 489 | excerpt |
| The one-third rule | no more than a third of the blade at a mowing | K-State | read |

So a mown lawn's standing blades run from its cut height to about 1.5 times it between cuts (75 to
110 mm at Guelph's advice).

**Shoot density.** Mowing lower raises shoot density and makes leaves finer and more horizontal ("as the
cutting height decreased, tiller density increased", the 1978 *Agronomy Journal* study, title and excerpt;
mowing above a species' range gives "a less dense turf with coarser leaf blades", Purdue, read). Counts:
creeping bentgrass putting greens 760–2,160 shoots a dm² through a season, that is **76,000–216,000 a m²**
(Moeller 2008, Michigan State thesis, excerpt; the scan could not be read); a ryegrass sward 5,815–7,414
tillers a m² and tall fescue about 3,080 (Praat 1995, read, already in the profile table). **No count for
a bluegrass or fescue lawn at 50–90 mm was read.** A lawn sits between the sward's field counts and a
green's.

**Leaf area.** Each 3.2 mm more cutting height on bluegrass adds 375 ft² of leaf to 1,000 ft² of ground,
about 0.375 of leaf area index (the Lawn Institute, quoted in a 1994 Michigan State newsletter; excerpt).
Grassland as a biome: 1.71 (0.29–5.0), Scurlock, Asner and Gower 2001 (read, grass-sward.md).

**Colour through the year, and by water and nitrogen.** NTEP's ratings (Morris, ["A guide to NTEP
turfgrass ratings"](https://ntep.org/reports/ratings.htm), read): genetic colour 1 light green to 9 dark
green, on unstressed turf; spring green-up 1 "straw brown" to 9 "completely green"; winter colour the
same scale; drought 1 = "100% leaf firing, complete dormancy"; and "Mowing direction causes difference in
light reflection and may influence color ratings" (raters work on cloudy days for that reason). A lawn
can stay dormant 5–6 weeks in drought, "Brown Means Dormant, Not Dead", watered at about 25 mm a week
(Guelph, read). Bluegrass is "medium- to dark-green color when properly fertilized" at 2–4 lb N a
1,000 ft² a season (Penn State, read). Reflectance by band of turf (Bremer and others 2011, *Crop
Science* 51:2212–2218 and 2219–2227; Lee and others 2011, *Crop Science* 51:323–332, NDVI against mowing
height): **not read**; radiometer bands near 559, 661 and 813 nm and NDVI against visual quality
r = 0.88 (a K-State report, excerpt). Southern Ontario's green-up and autumn dates: not found.

**Thatch** (Penn State, "Managing thatch in lawns", read): beneficial at 13 mm or less, a problem past
25 mm; about 25 % lignin, the rest cellulose and hemicellulose, mostly stem nodes, crowns and roots;
bluegrass, creeping red fescue and creeping bentgrass form it, ryegrass and tall fescue (bunch grasses)
do not; "little evidence supports" clippings as its cause. Clippings are 75–85 % water and "release nutrients
into soil in as little as 14 days" (K-State, read). A cricket square keeps it to about 2 mm (Pitchcare, read).

**Wear** (Miller, NC State AG-726, ["Maximizing the durability of athletic
fields"](https://content.ces.ncsu.edu/publication/maximizing-the-durability-of-athletic-fields), read): a
soccer field wears first "in the middle of the field, in front of the goal mouths", then sidelines and
corners; an American football field "between the hash marks"; by hours of use a year: up to 200 good,
400–600 some thinning, 800–1,000 significant thinning, past 1,000 significant loss. Bluegrass and ryegrass
are wear tolerant, fine fescue poorly suited to traffic, bermudagrass high (Penn State, NC State, read).
*Poa annua* colonises compacted, bare ground (NC State, read). A path's wear is the village's G209.

**Clover and the lawn's weeds.** In 17 suburban yards at Springfield, Massachusetts, 63 species, most not
planted; the commonest flowers dandelion and clover (Lerman and Milam 2016, *Ann. Entomol. Soc. Am.*
109(5); abstract). Dandelions flower again "within 24 to 48 hours" after a cut, peaking in May and August
(Brampton, read). Percent cover of clover and weeds in residential lawns of seven US metro areas (Wheeler
and others 2017, *Landscape and Urban Planning*): not read. White clover's share in an Ontario lawn: not
found.

**The mower's stripe** (Odom, NALP, ["The art of mowing
patterns"](https://blog.landscapeprofessionals.org/technically-speaking-the-art-of-mowing-patterns/),
read): blades bent away from the viewer look lighter, "more blade surface" toward the light; blades bent
toward the viewer look darker, only their tips showing; cool-season grasses bend more easily, warm-season
ones need a roller; taller cuts bend more; the direction is changed about every two weeks. Reel mowers cut
stripes and checks into sports fields (K-State, read). They last about a week (a patent, excerpt). The
size of the light-to-dark contrast against view direction: **not read** (no measurement found; the
lawn's BRDF below is the route to it).

**A lawn's directional reflectance.** A lawn is an erectophile canopy (leaves near vertical), and its
nadir-normalised anisotropy depends strongly on wavelength through multiple scattering: strongest where the
leaf absorbs (blue, red), weakest in the green and near infrared (Sandmeier, Müller, Hosgood and Andreoli
1998, "Physical mechanisms in hyperspectral BRDF data of grass and watercress", *Remote Sensing of
Environment* 66:222–233; abstract). Sampling every 15° of zenith and 30° of azimuth captures it except at
the hot spot (Sandmeier, Hosgood and Andreoli 1998, JRC; abstract). The magnitudes (the hot spot's peak,
the forward rise): not read.

### The other kinds

Each kind's dominant grasses, with the numbers read. Floras' figures are ranges of the species, not of
a stand. FEIS is the US Forest Service's Fire Effects Information System (species reviews, read as
fetched); Kew is GrassBase; FNA's text was read through NEON's biorepository mirror (FNA's own site
refused).

**Unmown amenity grass, verge, old field (MG1, *Arrhenatheretum*).** "Coarse-leaved tussock grasses,
notably *Arrhenatherum elatius*" over a fine layer of red fescue and smooth meadow-grass; "a large amount
of standing dead material in winter", litter all year; umbellifers' "creamy-white haze" in late spring
and summer (Rodwell 1992, *British Plant Communities* 3, MG1; abstract). False oat-grass culms 50–180 cm,
blades 10–40 cm × 4–10 mm, an open panicle 10–30 cm (Kew GrassBase, excerpt).

**Hay meadow (MG5; Ontario's timothy and clover).** MG5 runs from "a tight, low-growing sward" to "a fairly
lush growth up to 60 cm", red fescue, crested dog's-tail and common bent the commonest grasses, the forbs
"always ... a substantial proportion", exceptionally 95 % of the cover (Rodwell 1992, MG5; abstract).
Timothy: a "perennial bunchgrass", culms 51–102 cm, blades 7.6–33 cm, a cylindrical spike-like panicle
about 15 cm, flowering June to September, cut for hay "a few days after maximum flowering" (Esser 1993,
FEIS; read). The meadow community (G140) already carries MG3/MG8's forbs.

**Pasture, short and tussocky.** Under continuous cattle grazing short, often-grazed patches and tall,
rarely grazed ones stand side by side and the pattern holds for years; at target heights of 6 cm
(moderate) and 12 cm (lenient) the short patches are 0.72 and 0.32 of the area (0.19 very lenient), and
the tall patches larger as stocking falls (the Göttingen grazing experiment, *Grass and Forage Science*
2018, doi 10.1111/gfs.12389; excerpt). Tufted hair-grass culms 20–120 cm, blades 2–33 cm × 1–4 mm, an open
panicle 10–30 cm, flowering May to August, the green leaves overwintering under "dead but undeteriorated
leaves from the previous summer" (Walsh 1995, FEIS; read). Soft rush 46–122 cm tall and 30–61 cm across
(a University of Washington protocol, excerpt); a rush pasture's graminoids 78.8 cm mean (Irish
Vegetation Classification GL2, excerpt). The 2 m height mosaic (Olofsson and others 2008) is
grass-sward.md's.

**Tallgrass prairie** (FEIS: Uchytil 1988 and 1993, Steinberg 2002, Walkup 1991; FNA; all read).

| Species | Habit | Leafy canopy | Flowering culms | Leaves | Head | In flower | Colour |
|---|---|---|---|---|---|---|---|
| big bluestem | rhizomatous sod, bunches on dry ground; tillers about 1 cm apart | 0.75–0.9 m by midsummer | 0.9 m on slopes, 2.1–3.6 m on bottomland | 5–50 cm × (2)5–10 mm | 2–6 digitate racemes ("turkey-foot"), 5–11 cm, "usually purplish" | July, to August–September | stands "steel gray to wine red"; stalks stand through snow |
| little bluestem | bunchgrass: dry-site clumps 10–25 cm across and 13–25 cm apart, 100–300 stems in a 10 cm bunch, bare ground between | leaf height 51 cm wet, 8–13 cm xeric | 0.5–2 m | 20–36 cm | rames 3.5–5 cm | August–September | "light green" in summer, "a purplish- or reddish-brown" at maturity, red in autumn and winter |
| Indiangrass | short rhizomes, "distinct bunches" | — | 50–240 cm | 10–70 cm × 1–4 mm | panicle 20–75 cm, "a striking yellow or golden color" | July–September | — |
| switchgrass | sod (lowland) or bunch (upland) | 0.9–1.5 m | 1.5–2.1 m | 20–50 cm × to 15 mm | open panicle 15–46 cm | July–August | "remains standing throughout the winter" |

Big bluestem was 70–90 % of tallgrass vegetation historically; its foliage cuts the light at the soil by
up to 58 %; fuel 443–1,032 g/m², litter back to unburned levels 2–5 years after a fire (Uchytil 1988);
little bluestem's standing dead 430 kg/ha and litter 3,490 kg/ha unburned (Steinberg 2002).

**Woodland floor.** Pennsylvania sedge: "low-growing, grasslike rhizomatous", "clustered, resilient,
persistent tufts", leaves 10–45 cm, flowering mid-April to mid-May in southern Ontario (Cope 1992, FEIS;
read). Wavy hair-grass 5–20 cm × 0.3–0.8 mm, filiform (Kew, already a profile). False brome culms
30–90 cm, blades 15–35 cm × 4–12 mm, "flaccid", one drooping raceme 6–20 cm (Kew, excerpt). Wood melick
is a profile already.

**Dune.** Marram grass (*Ammophila arenaria*): "caespitose. Rhizomes elongated", culms 50–120 cm, blades
20–60 cm × 2–6 mm, "convolute" and "stiff", a dense panicle 7–22 cm × 1–2.5 cm (Kew GrassBase, read);
American beachgrass culms 50–100 cm, blades 4–8 mm unrolled, flowering July to September (Gleason and
Cronquist via NEON, read). Shoot density and bare sand: not found.

**Steppe bunchgrass.** Bluebunch wheatgrass: "densely tufted culms" 30–100 cm, divergent awns; in central
Utah growth from 8 April, heads out 14 June, seed ripe 17 July, dry by 4 September, dormant in summer
(Zlatnik 1999, FEIS; read). Idaho fescue: "strongly caespitose", a leaf tuft 15–25 cm high "usually more
than 1/2 the length of culms" (0.3–1 m), first bloom about 14 June, dry about 21 September, "The foliage
cures well" (Zouhar 2000, FEIS; read). Bare ground 2–7 % (with 7 % rock) in the Blue Mountains'
fescue associations, fescue outnumbering bluebunch 2:1 undisturbed (USFS PNW-GTR-641, excerpt); basal
and crown cover 30–60 % on sagebrush-grass sites (NRCS, excerpt). Feather grasses' awns often over 30 cm,
to 50 cm (Watson and Dallwitz, excerpt).

**Alpine and tundra tussock.** Cottongrass (*Eriophorum vaginatum*): tussocks 5–80 cm high with
"abundant, persistent dead leaves", 1.25 to over 11.25 a m² across 34 Alaskan plots, usually under 50 cm
apart, moss hollows between, leaves 0.5–1.2 mm, heads 1.7–5 cm in fruit with white bristles 6–19 mm,
flowering late April to mid-July, dead leaves intact for years (Innes 2014, FEIS; read). Bigelow's sedge:
"not tussock-forming", stoloniferous, culms 10–41 cm, "stiff, dark-green" leaves, last year's dried
leaves persisting (Matthews 1992, FEIS; read). Mat-grass is a profile already.

**Wet margin** (where G116 stands). Reed canary grass: rhizomatous, a sward or tussocks to 1 m across,
0.6–2 m, blades 5–25 mm wide, a panicle 5–30 cm brown by midsummer, stands near 100 % cover at
520–1,180 shoots a m², shoots collapsing into a mat in late summer, litter over 80 % of the biomass in May
(Waggy 2010, FEIS; read). Common reed: to 6 m, blades 10–60 cm × 1–6 cm, a feathery panicle 15–50 cm,
flowers persisting through winter, 12–93 stems a m², litter to 46 cm (Gucker 2008, FEIS; read): a reed
bed, not a sward.

**How kinds mix.** At a metre: the sod against the tussock (G137), a pasture's short and tall patches
(above), little bluestem's clumps 13–25 cm apart. At tens of metres: the 2 m height mosaic (Olofsson
2008) and the patches of stocking (Göttingen). At a hundred metres: the site, its moisture and light
(G140's Ellenberg axes), and its use (mown, grazed, left), which no source read gives as a scale of its
own; it is a scene's decision.

## 3. What makes drawn grass read as grass

Features from what has shipped and been published, each with its cost and whether the sward has it.
Most primaries could not be read (the Ghost of Tsushima slides exceed the fetch's size limit; Jahrmann and
Wimmer's draft too; Boulanger's paper and thesis refused); the entries say so.

| Feature | What it is | Source, status | Cost | The sward |
|---|---|---|---|---|
| A blade as a curve | a Bezier blade, more vertices toward the tip where it bends; 15 vertices near, 7 far | Wohllaib, "Procedural grass in Ghost of Tsushima", GDC 2021 (not read); secondary: [Stylized Station's thread](https://threadreaderapp.com/thread/1688939411575119872), [Unity-Grass](https://cainrademan.github.io/Unity-Grass/) | about 13 and 5 triangles a blade | ribbons of 5 and 3 triangles; a curved axis, not a Bezier |
| Fewer, wider blades with distance, continuously | a patch's blade count falls with distance and the blades left widen to keep its cover | AMD GPUOpen, ["Procedural grass rendering"](https://gpuopen.com/learn/mesh_shaders/mesh_shaders-procedural_grass_rendering/), read; figures not taken (licence not read: its appendix code states none) | a mesh shader's patch of blades | the coarse rung keeps every shoot (width fit 0.75–1.25); the hand-off thins near blades and thickens cards by hash, it does not widen |
| A blended LOD switch | near the switch the near vertices move onto the far shape | GoT (secondary) | none | the hand-off is a dither of whole parts |
| Rounded normals | normals tilted outward across the blade so a flat blade reads round | GoT (secondary); Horizon's absolute-value normal, never facing away (Sanders, GDC 2018, garbled transcript, secondary) | none | flat ribbon normals |
| Edge-on blades turned to the eye | blades near edge-on widened or turned slightly toward the camera | GoT (secondary); [GodotGrass](https://github.com/2Retr0/GodotGrass), MIT, read | none | none |
| Normals toward the ground's far away | blade normals blend to a clump or terrain normal with distance, against specular aliasing | GoT (secondary) | none | none |
| Root darkening | occlusion by height in the blade, fading with distance ("dark spots at a distance looked unnatural") | AMD (read: root darkening by a power of the height in the blade, brightness noise; figures not taken, licence not read); Unity-Grass (secondary) | one value a vertex | stored (section 41 ao); read behind a switch, off, and faded out by the hand-off (G245, section 10) |
| Colour along the blade and by clump | a gradient root to tip times a clump's colour; Voronoi clumps drive height, colour, facing and lean | GoT (secondary); Unity-Grass | none | one colour a kind |
| Short-blade folding | a short blade's vertices folded at the middle into two blades: twice the apparent density | GoT (secondary) | 0 triangles | none |
| Translucency | thickness, absorption and scattering per vegetation; GoT outputs translucency and AO values | Sanders (secondary); GoT summary (secondary) | a term in shading | **none for grass** (the blade is not a transmitting part) |
| Shadows | GoT: impostors approximating grass height cast, plus screen-space shadows for fine detail, "full compute and vertex-pixel shadow pipelines were judged too costly"; Horizon: separate caster geometry, a fixed shadow LOD a cascade | GoT summary ([gist.ly](https://gist.ly/youtube-summarizer/procedural-grass-systems-in-ghost-of-tsushima-achieving-art-direction), secondary); Sanders (secondary) | an impostor height pass; a screen-space march | the nearest cascade at rest; no contact shadow (G119's second step) |
| Far field | GoT: artist-authored textures stand for the far grass; Horizon: far animation off, clumps scaled down | GoT (secondary); Sanders (secondary) | a texture | the ground's far colour (G141) |
| Clumping | Voronoi clumps with a pull to the centre | GoT, Unity-Grass (secondary) | none | crowns and tussock lattices (G137) |
| Wind as travelling patches | 2D noise scrolled along the wind sets strength and bend, a sine bob added | GoT (secondary); Horizon: a cascaded 3D wind texture (secondary) | a texture read | four plane waves grounded in the canopy mixing layer (R95) |
| Culling per blade | orientation, frustum, distance and occlusion per blade; up to 75 % culled | Jahrmann and Wimmer 2017, I3D (abstract; the 75 % from a poster, excerpt) | a compute pass | per pair (instance, cluster) |

**A blade's optics.** Chlorophyll absorbs across 400–750 nm with its minimum near 550 nm; little absorption
from 750 to 1,250 nm, where reflectance and transmittance are both high (Jacquemoud and Baret 1990,
PROSPECT, excerpt). A grass leaf's transmittance in the visible: **not read** here (G237 read visible means, section 7) (the maize and wheat
measurements found were refused or would not parse; 43 North American grasses were measured from 350 to
2,500 nm by Slapikas and others 2024, *JGR Biogeosciences*, abstract, no figures taken). The engine's
broadleaf rule is 0.8 of reflectance (R164), and its needle 0.47 (Hovi and others 2022, read for R164);
neither is a grass leaf's. The cuticle's first-surface reflection, white and strongest at grazing and
forward, is the sheen of a field seen toward the sun (memory; Vanderbilt and Grant on leaf polarisation,
not read).

**Honami.** The wave-like motion of a crop in wind is honami (Inoue 1955, named in Py, de Langre and Moulia
2006, *J. Fluid Mech.* 568:425–449, abstract): their field video of wheat and alfalfa found the waves'
frequency and wavelength set by the plants' stiffness, locked in near their natural frequency, not the
mixing layer alone. The eddies' spacing of about 8 shear lengths and convection at about 1.8 U(h)
(Raupach, Finnigan and Brunet 1996, read as arXiv:1601.07960 restates it) are R95's, with its 1.4 m wave at 1.8 m/s (grass-sward.md, "Engine
hand-back: field sway"). What the near sward lacks is not the wave but its **look from afar**: past the
cards a honami is a moving brightness on the ground (the blades' sheen tilting), which the far ground does
not draw ("far-ground wind sheen", flora.md).

## 4. The reading: what this means for the engine

*A recommendation, kept apart from the sources above.*

**The two kinds of grass a world draws differently.** At 3840 × 2160 with the renderer's 55° vertical
field of view a pixel is 4.82 × 10⁻⁴ rad at the centre. So:

| Object | 1 pixel at | 4 pixels at |
|---|---|---|
| a red fescue leaf, 0.5–1 mm | 1.0–2.1 m | 0.3–0.5 m |
| a bluegrass or ryegrass leaf, 2–4 mm | 4.1–8.3 m | 1.0–2.1 m |
| a tall fescue leaf, 8–13 mm | 17–27 m | 4–7 m |
| a mown lawn's 50 mm pile, its height | 104 m | 26 m |
| a tussock or clump, 0.1–0.5 m | 207 m–1 km | 52–260 m |
| a meadow's 0.3–0.6 m stand, its height | 0.6–1.2 km | 155–310 m |

and a walker's eye at 1.7 m sees the ground at 25 m at 3.9° of elevation, where one pixel covers 1.2 cm
across the view and 18 cm along it (at 10 m: 9.6°, 0.5 cm and 2.9 cm). Two consequences:

- **A lawn's blades are geometry only within a few metres.** A 2–4 mm leaf is under a pixel past 4–8 m;
  past that a lawn is a surface whose look is its BRDF (the leaves' angles, the stripes' lean, the
  sheen), its colour and its mosaic. Today's sward hands over at 21–29 m for every entry, which for a lawn
  is five times further than a blade is resolved. A sub-pixel blade still draws, as aliased noise: the
  pixel samples whichever blade it hits, so edges crawl and the highlight sparkles as the eye moves, and
  the owner judges pictures with no temporal anti-aliasing to hide it. That geometric and specular
  aliasing, not wasted triangles alone, is why a lawn's blades stop at the pixel. A lawn needs **dense** blades in a small radius and a **turf surface** beyond it, and a hand-off band of its
  own (a band per entry, not one tunable for every sward), better stated in projected size than in metres,
  since a band in metres ignores the resolution and the field of view (the 11520 × 2160 surround, other
  fields of view) where the table above is in pixels.
- **A meadow's blades are visible far further by their length than by their width.** Its silhouette
  against the light and the sky, its seed heads and its height steps are what reads, to a hundred metres
  and more; the cards and their top edge carry it. Its levels' problem is the silhouette and the light,
  not the blade count.

**What a lawn costs as geometry.** At a lawn's chosen leaf area index of 3 (inside the grassland range
1.7 ± 1.2, Scurlock and others, read; the Lawn Institute's 0.375 per 3.2 mm, excerpt, would give more),
75 mm leaves 3 mm wide (one side 2.25 cm² as a rectangle) are about 13,000 leaves a m² (**chosen**,
derived). That is a **lower bound**: a leaf tapers, and at a taper factor of about 0.6–0.7 of the
rectangle's area (chosen) the same leaf area takes about 19,000–22,000 leaves. At one triangle a leaf
(G141 stage 4's sliver) inside 6 m of the eye — about 17 m² of ground in a level 4K view (the ground first
meets the view 3.3 m out, across 85.6° of width), about 30 m² looking a little down — that is 0.23 to 0.4
million triangles at the lower bound (about 0.35 to 0.6 million with the taper), a sixth of one meadow
tile's near drifts (2.62 million, G167) at the lower bound. The full canopy is affordable as geometry
**only because the radius is small**; at 25 m (about 460 m² in view) it would be at least 6 million.

**What a sward profile must gain** (each with its grounded range from section 2):

| Parameter | Range | From |
|---|---|---|
| species of a lawn | Kentucky bluegrass 2–4 mm × 76–102 mm unmown; creeping bentgrass 2–5 mm; chewings and hard fescue (fine, bunch); annual bluegrass; warm-season bermudagrass 1.5–3 mm, zoysia 2–4 mm, St. Augustine 4–10 mm | NC State, Duble, Kew |
| a seed mix in one patch | up to four profiles by share (60/20/20 Guelph; 60–75/15–25/10–20 OMAFRA, excerpt, not pinned until read) | Guelph, Penn State |
| culm and head | culm height range (timothy 51–102 cm; bluestem 0.9–3.6 m), the head's type (panicle, spike, digitate racemes, cotton), length (7–75 cm), colour, flowering months, persistence (switchgrass stands all winter) | FEIS, Kew, FNA |
| leaf form | flat or rolled (marram convolute, mat-grass setaceous), stiff or lax (false brome "flaccid"), glaucous | Kew |
| season | green-up, flowering, senescence colour (little bluestem red-brown; Indiangrass golden heads), summer dormancy (bluebunch, a drought lawn), winter straw | FEIS, NTEP, Guelph |
| standing dead | a share by kind and season (MG1 "a large amount" in winter; cottongrass's persistent dead leaves; prairie standing dead 430 kg/ha) | Rodwell, FEIS |
| condition | a lawn's water and nitrogen as its NTEP colour (1 light to 9 dark), drought as leaf firing | NTEP |
| management | the cut and its interval (a lawn 1 to 1.5 × its cut height between cuts), the mowing direction, grazing's two heights (6 and 12 cm) and short share (0.19–0.72; Göttingen's figures an excerpt, not pinned until read) | Guelph, K-State, Göttingen |

**How many kinds a frame carries.** The frame's cost is set by triangles in reach and the pairs the
inner ring holds, not by how many kinds stand there: a patch of one kind costs what a patch of another
does at the same triangles (the G137 forms changed the v36 frame by tenths of a millisecond at the
placements' pair budget, grass-sward.md). Variety costs **meshes and images**: each kind, density class
and variant is a mesh with its cluster DAG and its card and ground bakes, resident whether or not a
frame draws it (the forest's 52 field meshes; four forms × four densities × two variants = 32). The
budget is therefore memory and cook time, and G240 counts a sward mesh's resident bytes; until
then the recommendation is a palette of about **eight kinds in a scene, two variants and four density
classes each** (64 meshes), chosen by the scene, with the seed mix (one mesh holding several species)
the way a lawn gets its variety without more meshes.

**How a community of kinds is placed: extend, do not replace.** The meadow community (G140) already places
species by Ellenberg's moisture and light with a Gaussian response, and the stature rule picks a sward
form from the same moisture. The grass kinds fit it as members whose covers decide which sward families a
cell draws, with **use** (mown, grazed, left) a third axis the scene paints, since the sources make use,
not site, the decider between a lawn, a pasture and a meadow on the same ground. Replacing the rule would
throw away its determinism and its tests for nothing the sources ask.

**What a scene or a game says.** A grassland entry names a kind (`lawn`, `amenity`, `hay`, `pasture`,
`prairie`, `woodland`, `dune`, `steppe`, `tundra`, `wet`), and the kind names its families, community and
defaults; a lawn adds its mix, cut height, mowing interval and stripe direction and width. Paint (the
existing masks) says where; use is a paint layer. A game asks for a lawn by kind, not by profile.

**A lawn on an authored ground mesh (G229)** needs the same lawn as a terrain's, placed on a primitive by
its material: the sward's placement reads the mesh's triangles (their heights and normals) where it reads
the terrain's, under the same exclusion, and the turf surface (below) is a material layer the mesh's
primitive can name. Its blend band against paving is a ground-material question the turf surface shares.

### The levels' requirements (for G236's later legs)

What must be conserved across every hand-off (near blades to coarse, coarse to card, card to ground, and
for a lawn blades to turf surface), each measurable by G236's tool:

1. **Coverage at the elevation the hand-off is seen at.** A walker sees the 21–29 m band at 3.4–4.6°;
   the card is held to the near form at 10°, 30° and 60° (91 %, 99 %, 96 %, G136), not at 4°. The card's
   coverage must be measured and held at 2–5°.
2. **Mean colour**, as a CIELAB difference against the side it replaces, under the sun with and against
   the light; the threshold is G236's to state (a ΔE*ab of about 2.3 is the commonly quoted just
   noticeable difference: memory, not read tonight).
3. **The silhouette's height against the sky**: the canopy's top envelope (its upper percentiles of leaf
   height), so a card's flat top edge and a ground's zero height do not lower the horizon of a field.
4. **The highlight**: the canopy's distribution of leaf normals (an erect canopy's, Sandmeier 1998), so
   the sheen toward the sun and the darkening away from it survive onto the card and the ground; a flat
   ground's normal is the wrong lobe. For a lawn this is the stripe's lean.
5. **The occlusion of the base** (section 41's ao once read) and its fade with distance.
6. **The motion's amplitude**: a field that sways near must not freeze at the card or the ground; past
   the cards the honami is a moving sheen.
7. **The canopy's shadow on itself at a grazing sun**: blades shade and occlude one another, most of
   all when the sun is low, and a lit ground or card that drops this brightens the field where it
   should darken.
8. **Parallax and depth across the card-to-ground step**: a canopy has a thickness the eye sees move
   against what stands behind it, and a ground with no height loses it at the step.
9. **The highlight under minification**: the distribution of normals filtered as it shrinks (Toksvig's
   or LEAN mapping's kind of filtering), so a far field keeps its sheen as a broader lobe rather than
   losing it to averaged normals or sparkling with aliased ones (Toksvig 2005, Olano and Baker's LEAN
   mapping 2010: memory, not read tonight).

**Where each scale stops being distinguishable** is the table above: a lawn's blade at 4–8 m, a meadow's
blade by width at 2–27 m but by length past 100 m, a clump at 50–250 m, the 2 m height mosaic to the
horizon. So the levels a world needs are: **blades** to the blade's pixel (a lawn 6–8 m, a meadow as
now); **clumps** (cards) to a clump's few pixels, which for a meadow is past today's 64 m; and **a
surface** whose BRDF, colour, mosaic and motion carry the rest.

**The far field of a lawn** is a ground with a lawn's reflectance: the canopy's colour at the view's
elevation (G141's cover law, taken per pixel rather than at one stated 10°), the stripes as alternating
leaf lean along the mowing direction (lighter where the blades lean away from the eye), a mosaic of
species, clover and weeds at a metre and wear where the use is, and the season's colour. None needs a
triangle.

## 5. The plan

Rows G237 to G246 in `docs/roadmap.md`, listed here in order of work, the order that shows the owner the
most the soonest (G245 and G246 are the second halves of G237 and G238, split so that each row is a
night's work or less). "Stand" says where the owner would look.

| Row | What | The owner sees | Stand | Budget | Depends on |
|---|---|---|---|---|---|
| G237 | Light through a blade: the blade a transmitting part (a grass leaf's transmittance read first), the foliage variant of the resolve compiled for a scene with a sward | a meadow glowing against a low sun | `content/test-scenes/meadow/community`, its markers at sky hour 18–19 facing the sun; the forest staging's grass clearing (the coordinator flies) | a transmission term on blade pixels; the foliage variant compiled for sward scenes (R240); zero for a scene with no sward | R95, R164, R240 |
| G245 | Section 41 in the resolve: the sward vertex's ao, hue and age read (R95's open item, G119's first step), the base's occlusion fading with distance | dark bases in the sward under traced shadows, no longer "a uniformly lit mat"; blade-to-blade colour | as G237's | three bytes a sward vertex read (ao, hue, age); `k_sward_version` moves; zero for a scene with no sward | G237, R95 |
| G238 | Mown turf, stage 1, the lawn's profiles and its mix: the lawn's species (Kentucky bluegrass, creeping bentgrass, chewings and hard fescue, annual bluegrass), a seed mix of up to four profiles in one patch, at today's densities and band | a lawn's species and their mix in one patch, its colour and texture right before its density is | a new `content/test-scenes/lawn/` (a 64 m park lawn, a path, low sun), standing on it at 1.7 m | data and cooks; a patch of a mix costs what a patch of one profile does | G245, G137 |
| G246 | Mown turf, stage 2, dense near blades: one-triangle blades at a lawn's leaf area near the eye, and a hand-off band of the entry's own (a lawn's ends at 6–8 m), after G236's measure | a park lawn at his feet that is a lawn, not a sparse ribbon field | the lawn scene, standing on it at 1.7 m | at least 13,000 leaves a m² as single triangles inside 6 m, 0.23–0.6 M triangles a view; under today's 25 m band it would be at least 6 M | G238, G136, G141 |
| G239 | Mown turf, stage 3: the lawn past its blades, a turf surface (a terrain layer and a mesh material) whose reflectance follows an erect canopy's and the mowing stripe's lean, from a published canopy reflectance model; and the far colour by view elevation | stripes across a park from 20 to 200 m that change as he walks round them; no card band on a lawn | the lawn scene from its edge and from a bench 30 m off | a shader term on the layer's pixels only; zero for a layer that names no turf | G246 |
| G240 | The kinds: profiles and recipes for the grasses section 2 read (false oat-grass, timothy, big and little bluestem, Indiangrass, switchgrass, marram, bluebunch wheatgrass, Idaho fescue, cottongrass, reed canary grass, Pennsylvania sedge), each with its habit, spacing and ranges, and a profile's new fields (culm height, leaf form, flowering months, autumn colour) | eight biomes' grass in one row of stands, each its own look | a new `content/test-scenes/grass-kinds/` row of 20 m stands | data and cooks; no frame cost beyond the meshes; meshes counted | G137 |
| G241 | Seed heads: flowering culms and their heads (panicle, spike, digitate racemes, cotton) as parts of a patch by the profile, standing by `day_of_year`, carried into the card bake and the far colour | a hay field in June with timothy's spikes over the leaves; a prairie's purple and gold in September; cottongrass white | the meadow community scene at day 170; the kinds scene at day 250 | a culm and head a few triangles each at a stated share; cards rebaked | G240, G167 |
| G242 | The year in the grass: green-up, flowering, senescence and dormancy as the blade's age and the far colour, standing dead by kind and season, a lawn's water and nitrogen as its colour, and the wet margin's (closes G168) | the same lawn and meadow at day 110, 170, 220 (a dry August) and 300 | the lawn and kinds scenes, four days | none beyond G245's bytes | G245, G240, G168 |
| G243 | Grassland by place and use: a scene's grassland entry names a kind, use (mown, grazed, left) is a painted axis, and the meadow community's rule takes the grass kinds as members | a park, a pasture and a verge on one hillside, meeting over a few metres | a new hillside fixture, from 50 m up and at the fence | at activation only (the community's 1.3 ms a tile, G140) | G240, G140 |
| G244 | A lawn's wear and its weeds: desire lines and goalmouth wear by use, *Poa annua* and bare soil where worn, clover and dandelion in flower at a share | the city's worn path across a lawn; clover patches; a June dandelion lawn | the lawn scene's desire line | placement only; meshes for two weeds | G246, G209 |

**Cautions for the rows' authors.**

- **G236 is not a dependency yet.** G246 waits for G236's measure, which its item says; its "depends on"
  cell gains G236 when G236's row lands on main (a dependency on a row that does not exist is refused by
  the documentation check).
- **G245 reads section 41 identically in every resolve variant**: the vertex tier, the traced shadows'
  module and the cascades' variant decode the same three bytes the same way, or a sward changes colour
  with `--shadows` or the device's tier. The deformed-vertex pool's rule covers positions, not these
  attributes, so it gives no such guarantee by itself.
- **A swaying sward is a ray tracing cost as well as a raster cost.** Under raster rt (the performance
  target) a deformed instance's clusters are rebuilt into the cluster acceleration chain every frame
  (R152 found the sward, deforming and never cached, nine tenths of what a traced frame builds at the
  worst place), so G246's 0.23–0.6 M swaying triangles are
  rebuilt every frame too. G246 states that cost, or chooses mown turf at rest (a cut lawn's blades are
  stiff and short), whose structures stay resident.
- **G246's band in projected size.** The hand-off is already applied per source (`apply_handoff` in
  `systems/renderer/src/scene.cpp`, from each source's own hand-off word), but the band is one tunable
  pair (`sward_handoff_band_tunable` in `systems/renderer/src/flora_motion.cpp`). A band of the entry's
  own is best given as a projected size (a blade's width in pixels), so it holds at the surround's
  11520 × 2160 and at another field of view.
- **G239's mesh material** is the turf surface as a material a mesh's primitive names; the path that
  places a sward on a mesh's primitive by its material is G229's, and G239 builds only the material.
  Sandmeier's abstract gives G239 its direction only ("erect canopy"); its row reads a full canopy
  reflectance model before it pins a number.

**And the Toronto lawn**: G229 (an existing row: grass on a mesh's primitive by its material, and a blend
between two ground materials) takes G238's and G246's lawn and G239's surface onto the city's authored
ground; its requirements are in section 4. It can follow G246 directly.

The order trades as follows: G237 and G245 are first because they change every grass in every scene
for the least work and close an item open since R95; G238 and G246 are the owner's city request and the
largest step a person sees, mown turf by the third and fourth rows; G239 is what a lawn is from the
street; G240–G242 are variety, which is data once the light and
the levels are right; G243 and G244 are the world's arrangement.

## 6. A sward that covers its ground (G255)

**Row** G255, 2026-12-01. **The owner's words**, as the forest proof of concept reports them (its need
190, the same day): "i can see significantly more terrain than grass in all cases". At the range's
ceiling, 1,024 leaves a square metre (`sward_in_range`), the cook's own `blade_cover_from_above` reads
0.07–0.10 for red fescue, 0.02–0.05 for mat-grass, 0.01 for wavy hair-grass and 0.06–0.08 for bent,
against 0.67 for cocksfoot and 0.78 for tall fescue (the forest's cooks). This section is the
grounding (read before the design was written), the measure, and the design; the sources are read as
section 2's are, and every number carries its status word.

### What a closed sward holds, by species

| Quantity | Value | Conditions | Source | Status |
|---|---|---|---|---|
| Red fescue, tillers a m² | **32,900–63,300** (ssp. *rubra* mixtures lowest, ssp. *trichophylla* highest) | amenity lawn, mown at 3 cm, sown at 40,000 seeds a m², three years | Svobodová, Martinek, Králíčková, Našinec and Šantrůček 2013, *Czech J. Genet. Plant Breed.* 49(2):70–76, [AGRIS record](https://agris.fao.org/search/en/records/65dfaf300f3e94b9e5db5a3f) | abstract |
| Tufted hair-grass, tillers a m² | 45,000 falling to 30,000 | the same trial, in monoculture | same | abstract |
| Perennial ryegrass, tillers a m² | about 5,000 (50 million a hectare) | an established dairy pasture grazed at 2.5–3 leaves | [DairyNZ, "Ryegrass"](https://dairynz.co.nz/feed/pasture-species/ryegrass) | read |
| Perennial ryegrass, tillers a m² | 5,815–7,414; tall fescue about 3,080 | field swards | Praat 1995 (grass-sward.md, "Sources and chosen bounds") | read |
| Live leaves a tiller | ryegrass "can only maintain 3 live leaves", a new one about every 8 days in mid-spring | NZ pasture | DairyNZ, same page | read |
| Live leaves a tiller | cocksfoot: defoliate "at or before 4–5 fully expanded live leaves" | dryland, Tasmania | Turner, Donaghy and Lane 2005, IGC, [UKnowledge](https://uknowledge.uky.edu/igc/20/themeA/164) | abstract |
| Live leaves a tiller | common bent held more leaves a tiller than ryegrass from June on (no count) | sheep-grazed swards held at 4 and 8 cm, Scotland | Marriott and Barthram, [FAO v9968e](https://www.fao.org/4/v9968e/v9968e0g.htm) | read |
| Leaf area index, grassland | 1.71 (0.29–5.0) | the grassland biome's records | Scurlock, Asner and Gower 2001 (grass-sward.md) | read |
| Leaf area index, biomes | grassland the second-lowest biome after desert (1.3 ± 0.9) | about 1,000 records | Asner, Scurlock and Hicke 2003, via [BioNumbers 113517](https://bionumbers.hms.harvard.edu/bionumber.aspx?id=113517) | read (the ranking and the desert's value only) |
| Mat-grass cover | 10–15 % *Nardus* in the acid grassland studied; the grasses between tussocks held at 4–7 cm | Scotland, 4.5 years, goats against sheep | Grant and others 1996, *J. Appl. Ecol.* 33, summarised by [Conservation Evidence 585](https://conservationevidencejournal.com/individual-study/585) | read (a secondary summary) |
| Bare ground and moss under grazing | bare ground fell and moss cover fell with the sward's depth and shade after sheep were taken off | an English upland exclosure | the Moor House sward-structure report, [ERA Edinburgh](https://era.ed.ac.uk/bitstreams/b0e1a6e3-63ce-46bc-8688-7f38381d1749/download) | excerpt |
| Bare ground, short tussock grassland | about 5 % inside an exclosure, about 15 % grazed, 17 % in 1948 | New Zealand | grass-sward.md, "The floor under a sward" | abstract |

**What could not be pinned.** No tiller count for mat-grass, wavy hair-grass, common bent, cocksfoot,
tall fescue at hay height or Kentucky bluegrass was read (the counts found for bent are a putting
green's, 76,000–216,000 shoots a m², section 2, an excerpt); no leaf area index measured for a stand of
any one of these species was read; no cover from straight above (a nadir gap fraction or a percentage
of green cover) for a named sward was read; and no plot survey giving litter, moss and bare soil as
shares of a fine-leaved sward's floor was read. The cocksfoot and tall fescue leaf counts of an
Australian fact sheet, the 2.5 leaves a tiller a season of *Nardus*, the ryegrass leaf area index of
7.1 at 95 % interception (Brougham 1958) and the wheat canopy's extinction coefficient of 0.46 were
seen only as search excerpts and none of them is used; "Not read", below, lists them.

**What follows, derived.** A red fescue lawn at its read 32,900–63,300 tillers, at ryegrass's three
live leaves a tiller (**chosen**: no fescue count was read), with leaves 0.5–1 mm wide (Kew) and 3 to
4.5 cm long (a lawn stands at 1 to 1.5 times its 3 cm cut, section 2) tapering to about 0.8 of a
rectangle (**chosen**), carries a **leaf area index of about 2.2 to 4.3** (0.75 mm × 37.5 mm × 0.8 =
22.5 mm² a leaf, × 99,000–190,000 leaves a m²): inside
the grassland range read above, which is the check. A grazed ryegrass sward at 5,000–7,414 tillers and
three leaves is 15,000–22,000 leaves a m². So a closed sward of any of these kinds holds **10,000 to
200,000 leaves a square metre**, the fine-leaved ones the most, against the sward's ceiling of 1,024:
1 to 10 % of the leaves, and for a fine grass at most a twentieth.

**Its cover from above.** A canopy's gap from straight above is `exp(−k L)` for a leaf area index `L`
(Monsi and Saeki 1953, read as Bailey and Fu 2022 restate it), `k` = 0.5 for a spherical spread of leaf
angles (the convention the ground under a sward already uses, grass-sward.md; Campbell and Norman 1998,
a book, not opened; read as `0.5 / sin β` in Liu and others 2021, which is 0.5 straight down); an
erect canopy's `k` straight down is lower, so the figures below are an upper bound of the cover where
the leaves stand up. At the read grassland range, L 0.29–5.0, the ground hidden from above is
**0.13 to 0.92**, 0.57 at the mean 1.71; at the forms' design leaf area indices (1.5 to 4,
`sward_default_floor`) **0.53 to 0.86**; at the lawn's derived 2.2 to 4.3, 0.67 to 0.88. A closed sward of
any kind hides half its ground or more from above; a drawn sward that hides a tenth of it reads as
terrain. **The gap is the model's, not the kinds'**: a fine-leaved grass covers its ground in the
field by its number of leaves, which the engine caps at 1,024, and not by its width, which the profiles
already take from the floras.

**What lies between the leaves in the field.** Below the live leaves of a closed sward are its lower
leaves (dead and dying, the "thatch" of a lawn, section 2: 13 mm or less is a healthy lawn's), litter,
moss where it is wet or shaded and the sward short, and bare soil where it is grazed or worn (5 to
17 % in the short tussock grassland read; falling when grazing stops). No survey read gives these as
shares of a fine-leaved sward's floor, so the floor's shares stay G141's design values
(grass-sward.md, "The floor under a sward"), whose direction the readings above agree with.

### The measure

A cook's `provenance.json` now carries, beside `blade_cover_from_above` (the drawn near leaves' mean
cover of the cell from straight above, the ground bake's own), **`target_cover_from_above`**: the gap
law's `1 − exp(−0.5 L)` for the canopy leaf area `L` the ground bake stands for (the form's
`canopy_lai`, or the drawn leaf area where that is more), and **`blades_m2_for_target_cover`**: the
drawn leaves a square metre that would hide the target at this recipe's leaf shape, the gap law's
count `N ln(1 − target) / ln(1 − cover)` (`SwardGround::target_cover`,
`sward_blades_for_cover`). `domain/flora/tests/sward_cover_tests.cpp` holds the figures the two helpers give (and engine-content's `flora_tests.cpp`, "a sward cook's provenance holds its cover target", cooks a small cocksfoot patch and holds both keys of its `provenance.json` to them), profile by
profile, at the ceiling, the meadow's dense recipe with the species swapped (1,024 leaves, 4 a shoot,
grown 0.45–1, the form the recipe's own; identical in `msvc-release` and `msvc-debug`, no driver):

| Profile | Form (canopy L) | Drawn L | Cover from above | Target | Leaves a m² for it | Short by |
|---|---|---|---|---|---|---|
| red fescue | tall sod (4.0) | 0.19 | 0.092 | 0.865 | 21,300 | ×21 |
| mat-grass | tall sod (4.0) | 0.14 | 0.072 | 0.865 | 27,400 | ×27 |
| wavy hair-grass | short sod (2.0) | 0.07 | 0.038 | 0.632 | 26,200 | ×26 |
| bent | short sod (2.0) | 0.24 | 0.109 | 0.632 | 8,900 | ×8.7 |
| cocksfoot | tall sod (4.0) | 2.40 | 0.659 | 0.865 | 1,900 | ×1.9 |
| tall fescue | tall sod (4.0) | 3.53 | 0.781 | 0.865 | 1,350 | ×1.3 |

**The target is the lever.** The forms' canopy leaf area indices (1.5 to 4.0, `sward_default_floor`)
are G141's design values, not readings; tall sod's 4.0 sits near the top of the read grassland range.
At the read grassland mean, L 1.71 (Scurlock, Asner and Gower 2001), the target falls to
1 − exp(−0.5 × 1.71) = 0.575, and red fescue needs 1,024 × ln(1 − 0.575) / ln(1 − 0.092) = **about
9,100 ribbons** (×9, against 21,300 at L 4.0, **2.3 times fewer**), or about 13,400 to 14,200 slivers
(from the meadow's 0.648 and the case's 0.628 at 16,384), which the candidate below already passes.
Which leaf area a meadow should stand for is a choice the owner sees in the picture; it is not settled
here.

(The forest's cooks read 0.07–0.10, 0.02–0.05, 0.01 and 0.06–0.08 for the first four at their own
recipes; these are the meadow's.) **Where the model is short**, by the arithmetic: a drawn leaf of red
fescue is about 0.75 mm × 30 cm × 0.83 (the ribbon's taper) = 1.9 cm² of one side, so 1,024 of them are
a leaf area index of 0.19, and they hide 0.092 where the gap law at that leaf area would hide
1 − exp(−0.5 × 0.188) = 0.090: the drawn leaves hide what their area should, so **nothing is lost to
their shape or width** (the widths are Kew's). **By counts**: a red fescue sward needs some 21,000 of
these grown leaves, and a mat-grass or wavy hair-grass one 26,000–27,000, where the ceiling is 1,024
(and fewer still in a field, where a lawn's 100,000-odd leaves are 3–4.5 cm and a meadow's are long).
**By what it does not draw at all**: 95 % of a red fescue tall sod's leaf area (3.8 of 4.0), and with
it the lower leaves and the litter, is the ground bake's flat image (flora.md, "The ground under the
sward"), which from a walker's eye has no height and no parallax; that is what the owner reads as
terrain. The broad-leaved kinds come within twice their target at the same count, which is why the
forest's v67 let cocksfoot and tall fescue carry its hay meadow.

### The design, costed

*A recommendation; the costs are arithmetic here and measured below, on the meadow.* Three parts close
the gap, nearest the eye first. A swaying sward is rebuilt into the cluster structures every frame under
`--raster rt` (section 5, "Cautions"), so every triangle below is a chain cost as well as a raster one.

1. **More leaves near the eye, one triangle each, for every kind.** A leaf drawn as a sliver (its base
   the leaf's width, its apex the tip: G141 stage 4's sliver, G246's blade) carries 0.6 of a ribbon
   leaf's area at a fifth of its triangles, so a recipe can draw the field's count. **The band** where a
   1–2 mm leaf is still about a pixel at 3840 × 2160 is 2.1–4.1 m (section 4's table; 0.5–1 mm,
   1.0–2.1 m). The near rung already hands over where its coarse rung's error, twice the profile's widest
   leaf, is about a pixel (G236: 25 m for 12 mm), so the band is each kind's own without a new switch:
   about **4.2 m** for red fescue and mat-grass, 3.3 m for wavy hair-grass, 17 m for bent, 54 m (past the
   21–29 m card band) for tall fescue. **Triangles**: one a leaf, 16,384–32,768 a m² for a fine grass's
   target (the measure's 21,000–27,000 ribbon leaves are 33,000-odd slivers for red fescue). A walker's
   level view first meets the ground at 3.3 m, so a few m² of the band are in view standing and some 10 to
   15 m² looking down: **0.05 to 0.5 million** near triangles.
2. **A drawn blade that stands for several leaves past the band.** From the band's end to the cards, one
   sliver a shoot on its first leaf's axis at the shoot's summed width (AMD's fewer, wider blades, section
   3; G236 refused dropping leaves because the cover stepped, which the summed width keeps). Its cover is
   held to the near leaves' at the cook (`fit_lods`, ± a quarter). **Triangles**: leaves a m² over leaves a
   shoot, 5,461 at 16,384 and three a shoot, against the ribbon tall sod's 2,304 coarse: over the 300 to
   450 m² of ground in a walker's view between 4 m and the cards that is **1.6 to 2.5 million** triangles
   where the ribbons draw 0.7 to 1.0 million. This, not the near band, is the candidate's cost; a crown's
   leaves as one blade (twelve) would draw 1,365 a m², 0.4 to 0.6 million, at a coarser look.
3. **The ground under a sward drawn as what lies under a real one.** The bake already lays the leaves
   the engine does not draw over the floor by the gap law (G141); with more drawn leaves it lays fewer
   (95 % of a red fescue tall sod's leaf area at the ribbons' ceiling, 57 % at 16,384 slivers). What it
   lacks is height and the lower leaves' own colour and parallax, which G239's surface (for a lawn) and
   a relief of the baked height would give; neither is built here, and neither costs a triangle; their
   cost in the resolve and in memory is not stated here.

**Memory.** A sward mesh is resident for every variant and density class a scene names (the meadow's 32,
the forest's 48), drawn or not. One 1 m patch of 16,384 slivers and 5,461 coarse slivers holds about
66,000 vertices before clustering, against about 9,400 for the ribbon tall sod: about seven times the
bytes a patch, measured below from the cooked files.

**What is built** (below): parts 1 and 2 as one recipe parameter, `sliver`, off by default. It needs no
renderer, shader or key change: a recipe that does not name it cooks the same bytes under the same key,
so a scene that does not use it costs nothing, and the pair on the meadow is two cooks of one binary.

### What was built, and measured

**The switch.** `engine.flora.Sward`'s `sliver` (flora.md, "Grass sward"): near leaves one triangle
each, coarse blades one sliver a shoot at the summed width, `blades_m2` to 32,768. The candidate recipe
is `content/test-scenes/meadow/tall-sod-sliver.flora.json`: the tall sod (red fescue, three leaves a
shoot) at 16,384 leaves a m² beside its ribbon original, `tall-sod.flora.json` (768). The flora case
`sward cover: sliver leaves, one triangle each, and a coarse blade a shoot` holds the counts, the
ceiling, the parts limit, the key, the cover and the coarse fit; the two cover cases take 93 s together
in `msvc-debug`.

**The cook** (`tools/sward-cook.ps1 -Variants 4`, `msvc-release`, the same binary for both, 2026-12-01):

| | ribbons, 768 | slivers, 16,384 |
|---|---|---|
| cover from above (full density class) | 0.073 | **0.648** |
| target (tall sod, L 4.0) / leaves for it | 0.865 / 20,300 | 0.865 / 31,300 |
| drawn leaf area index | 0.149 | 1.81 |
| triangles a 1 m patch, all rungs | 6,240 | 21,942 |
| clusters a full patch / its distance form | 159 / 3 | 1,056 / 3 |
| one full patch's container / every patch and distance file (16 + 16) | 0.81 MB / 18.9 MB | 4.39 MB / 75.0 MB |
| cook time, sixteen patches with their bakes | 301 s | 503 s |

**The frame**, the meadow (`--terrain-far 0`), 3840 × 2160, `--raster rt --shadows rt`, the bounce
with its guide and memory, accumulation, micromaps, motion on, 15:00, a walker's eye 1.7 m over the
field at (6, 8) looking across it to (0, −12), held 20 s (601 frames); the copied-out `msvc-release`
engine-view of this row's code, one shared derived-data root, under the GPU lock, an RTX 5090; the
machine shared (others' CPU 36–48 %, other rows' builds and the card's queue between flights), so every
figure is an upper bound. Board power is `nvidia-smi`'s over the last 20 s of each run, not the
owner's meter:

| Flight | Frame ms, median (p95) | Visible pairs | Ray tracing chain | GPU memory used | Board power |
|---|---|---|---|---|---|
| ribbons, 1 | 13.52 (13.85) | 41,900 | 753 MB | 3,743 MiB | 391 W |
| slivers, 1 | **28.95 (29.40)** | 152,500 | 2,106 MB | 5,091 MiB | 424 W |
| ribbons, 2 | 13.37 (13.83) | 41,900 | 753 MB | 3,743 MiB | 396 W |
| slivers, 2 | **28.96 (29.59)** | 152,500 | 2,106 MB | 5,091 MiB | 422 W |

**Clusters, not triangles.** A sliver shares no vertex with its neighbours and the cluster builder
caps a cluster at 64 vertices (`max_vertices`, `domain/geometry/cluster.h`), so a sliver cluster holds
about 21 triangles: a full patch's 21,942 triangles are 1,056 clusters, 20.8 a cluster, against the
ribbons' 6,240 in 159, 39.2. Triangles grew 3.5 times, clusters 6.6 times, and the scene's pair table
5.9 times (436,583 to 2,561,383, the flights' `pair_breakdown`). A shoot's leaves sharing their base
vertices would roughly double the triangles a cluster (G256).

Two interleaved pairs, not three: the difference is fifteen times the millisecond under which a pair is
flown three times, and the second pair repeats the first within 0.15 ms. **The candidate more than
doubles the frame**: +15.5 ms and about +30 W where the stand fills the view,
+1.35 GB of cluster structures rebuilt every frame and +1.3 GiB of device memory, at 3.6 times the
visible pairs. By the design's arithmetic the coarse rung (one sliver a shoot past the 4.2 m band) is
most of that cost; the flights give totals only (no split by rung, and the summaries carry no per-pass
GPU times), so that is arithmetic and not a measurement. It is not shippable as it stands at the owner's settings, and a
crown's leaves as one coarse blade (a quarter of today's pairs past the band) is the next candidate
(G256). A scene that does not name `sliver` draws the same bytes: no renderer code changed.

**The pictures** (opened; a screen for defects, not the judge): from 3.5 m straight down the ribbon
meadow is its ground image with a few blades, and the sliver meadow a dense green whose texture moves
with the drawn leaves; at the walker's eye the ribbon meadow is a flat green floor with sparse blades,
and the sliver meadow a stand with height and depth to the trail's edge and up the far slope. **Seen
wrong**: from above, a straight grid of seams one metre apart, the ground image's tile edges, where the
drawn leaves' top view baked into the image is cut at the cell (at 0.07 cover it never showed); at the
walker's eye, lighter blotches a metre or two across in the near field, where a cell of a lower density
class (a quarter or a half of the leaves) stands beside full ones, the forest's need 190 (b) in small
(G257).

**For the owner's eye.** Cook both meadows (about five and eight minutes), then stand where the flights
stood, at a walker's eye on the field east of the trail looking across it to the birches, once with
each cook:

    <repo>\tools\sward-cook.ps1 -Preset msvc-release -Variants 4 -Out $env:ENGINE_LOCAL_ROOT\sward\g255-ribbons `
      -Recipe <repo>\content\test-scenes\meadow\tall-sod.flora.json
    <repo>\tools\sward-cook.ps1 -Preset msvc-release -Variants 4 -Out $env:ENGINE_LOCAL_ROOT\sward\g255-slivers `
      -Recipe <repo>\content\test-scenes\meadow\tall-sod-sliver.flora.json
    engine-view --scene $env:ENGINE_LOCAL_ROOT\sward\g255-slivers\scene.json --ddc $env:ENGINE_LOCAL_ROOT\sward\g255-ddc `
      --materials <a material pack with its generated sets> --terrain-far 0 --time-of-day 15 --time-rate 0 `
      --width 3840 --height 2160 --raster rt --shadows rt --tunable renderer.gi.mode=bounce `
      --tunable renderer.gi.guide=true --tunable renderer.gi.memory=true `
      --tunable renderer.reconstruction.accumulation=on --tunable renderer.shadow.micromaps=true `
      --tunable renderer.flora.motion=true

(and the same with `g255-ribbons`). The flights ran exactly this, offscreen with `--audio off`, a held
camera path at (6, 1.7, 8) looking to (0, 0.3, −12), `--benchmark` and `--capture`, from a copy of the
executables with no repository above them and every root named: exit 0, the captures opened. Walk from
there into the stand and back to the trail's edge, and look down at your feet: the near leaves end
about 4 m out, where one sliver a shoot takes over.

### A coarse blade a crown (G256)

**Costed first, from the cook's own numbers** (2026-12-02). `engine-content info` on G255's full
patches gives each rung's clusters (`leaf_clusters` is the near rung's; the cards are three): the
ribbons' near rung 3,840 triangles in 88 clusters (43.6 a cluster) and coarse 2,304 in 68 (33.9);
the slivers' near 16,384 in 785 (20.9) and coarse 5,462 in 268 (20.4). A one-triangle leaf that
shares no vertex costs three of a cluster's 64, so both sliver rungs sit at about 21 a cluster. The
two candidates the G255 measure named, at the meadow's tall sod (three leaves a shoot, four shoots a
crown, 1,366 crowns a m²):

| Form, a full 1 m patch | Near triangles / clusters | Coarse triangles / clusters | Patch triangles / clusters (its pairs) |
|---|---|---|---|
| ribbons, 768 (cooked) | 3,840 / 88 | 2,304 / 68 | 6,240 / 159 |
| G255 slivers, 16,384 (cooked) | 16,384 / 785 | 5,462 / 268 | 21,942 / 1,056 |
| a sliver a crown (arithmetic) | 16,384 / 785 | 1,366 to about 1,640 / about 70 to 80 | about 17,900 / about 860 |
| a shoot's leaves on one base (arithmetic) | 16,384 / about 430 | 5,462 / 268 | 21,942 / about 700 |
| both (arithmetic) | 16,384 / about 430 | 1,366 to about 1,640 / about 70 to 80 | about 17,900 / about 510 |

A crown's coarse blade is drawn once for every bake group (25 cm) its shoots reach, so a crown on a
group's edge is two; hence the range. Shared base vertices make a three-leaf shoot five vertices for
three triangles, about 38 triangles in 64 vertices. **In a walker's view** (300 to 450 m² of coarse
ground, some 10 to 15 m² of near band) the coarse rung is G255's 80,000 to 121,000 visible pairs and
the near band 8,000 to 12,000: a blade a crown takes the coarse rung to 21,000 to 36,000, the
ribbons' 20,000 to 31,000, and a shared base takes the near band to 4,000 to 7,000. **The frame's
lever is the crown**; the shared base is the pair table's (every pair is a cull thread every frame)
and the near band's. Both were built. The walker's-view estimate of the near band was about two
times low: the flights below count 20,383 visible near pairs (and 40,014 coarse ones for the crown).

**Built** (`engine.flora.Sward` version 5): `coarse_crown` and `shared_base`, each off, each needing
`sliver`, each left out of the canonical text when off, so neither the ribbons' nor G255's sliver
recipe moves a key or a byte (flora.md, "Grass sward"). A grass shoot's leaves are "alternate; nearly
always initially distichous" (Watson and Dallwitz, *The Families of Flowering Plants*, Gramineae,
version of 14 December 2000, read): two ranks in one plane from one sheath, which is what one base
edge a shoot draws; the edge lies across the shoot's first leaf's heading at the mean of its leaves'
widths, so the shoot's leaf area stays. **A known fault of that form**, which is off and measured
slower (below): the two base vertices are the shoot's first leaf's, so every leaf of the shoot takes
that leaf's hue and age at its base (a straw leaf on a green base, and the reverse) and its base
normal, whose vertical part is reversed for a leaf of the opposite rank (row G259). The crown's blade stands on its first leaf's axis at the
summed width of its leaves in that group, and `fit_lods` holds its cover to the near leaves' within a
quarter, as G255's. The coarse rung keeps its error (twice the profile's widest leaf), so the band
where the near leaves hand over stays at about 4.2 m: a blade a crown is coarser there (a red fescue
crown's twelve leaves are about 9 mm wide at the base, some four and a half pixels at 4.2 m at
3840 × 2160 and the flights' 55° vertical field of view),
which is the owner's to judge. The candidate recipe is
`content/test-scenes/meadow/tall-sod-crown.flora.json`, G255's tall sod with `coarse_crown` on (and
`shared_base` off). The flora case
`sward cover: a coarse blade a crown, and a shoot's leaves on one base edge` holds the fields' key
rule and the range's refusal naming each, the vertices a shoot, and the coarse count between the
crowns and half over (1,131 blades for 1,024 crowns at four leaves a shoot) for the crown alone (the
candidate) and for both. **The covers are held only by the long form**, `sward cover: the crowns'
and the shared base's covers from four views`, which every suite skips (about five minutes in
`msvc-debug`) and which runs with `ENGINE_SWARD_LONG_CASES=1` set: run it on a change to the coarse
rung, the crown's blade or `fit_lods` (from four 30° views the shared base's near leaves hide
0.2500–0.2504 where G255's hide 0.2502–0.2508, and the crowns' blades 0.2508–0.2564).

**The cook** (`tools/sward-cook.ps1 -Variants 4`, `msvc-release`, 2026-12-03; a full 1 m patch).
Re-cooked with this binary, one full patch of each of G255's two recipes has G255's build key and
source hash and the same bytes in 39 of 40 sections (the fortieth is the recipe's path the cook was
given):

| | a sliver a crown (`coarse_crown`) | and a shared base (`shared_base`) |
|---|---|---|
| triangles: near / coarse / cards | 16,384 / 1,497 / 96 | 16,384 / 1,497 / 96 |
| clusters: near / coarse / cards (the patch's pairs) | 785 / 80 / 3 (868) | 444 / 80 / 3 (527) |
| vertices; one full patch's container | 53,835; 4.12 MB | 32,429; 3.27 MB |
| every patch and distance file (16 + 16) | 65.4 MB | 57.3 MB |
| cook time, sixteen patches with their bakes | 680 s | 687 s |

**The frame**, as G255's: the meadow, 3840 × 2160, the owner's settings, the walker's held view at
(6, 1.7, 8) to (0, 0.3, −12), 601 frames three times, `renderer.frame.zones` on and `--census` (the
visible pairs by DAG level: the near rung, the coarse, the cards), the copied-out `msvc-release`
engine-view of this row, one derived-data root, one GPU lock a flight, `--wait-quiet 20`. **The
machine was busy** (others' CPU 34 to 95 %, other rows' builds and the card's line between flights,
this row's own cook beside the first round), so every figure is an upper bound; board power is
`nvidia-smi`'s median over the samples at 50 % utilisation or more, not the owner's meter. These are
**the first single flights, superseded** by the three interleaved rounds below ("Three interleaved
rounds"), which hold the frame and `trace` figures; this table keeps the shared base's and the memory
columns, which the rounds did not fly. Medians:

| Flight | Frame ms (p95) | Visible pairs: near / coarse / cards | `trace` | `clas` | RT chain | Device memory | Board power |
|---|---|---|---|---|---|---|---|
| ribbons, 1 | 14.65 (15.51) | 6,815 / 34,886 / 79 | 4.83 | 0.97 | 753 MB | 3,771 MiB | 380 W |
| G255 slivers, 1 | 33.54 (35.26) | 20,383 / 131,912 / 79 | 18.86 | 3.33 | 2,106 MB | 5,119 MiB | 391 W |
| a sliver a crown, 1 | **25.49 (27.00)** | 20,383 / **40,014** / 79 | 14.39 | 1.26 | 1,004 MB | 4,075 MiB | 384 W |
| and a shared base, 1 | 31.57 (33.91) | 14,413 / 40,014 / 79 | 19.82 | 1.15 | 828 MB | 3,836 MiB | 387 W |
| and a shared base, 2 | 31.76 (36.44) | 14,413 / 40,014 / 79 | 20.30 | 1.17 | 828 MB | 3,836 MiB | 384 W |
| G255 slivers, 2 | 33.22 (35.12) | 20,383 / 131,912 / 79 | 18.91 | 3.30 | 2,106 MB | 5,119 MiB | 387 W |
| ribbons, 2 | 14.91 (16.60) | 6,815 / 34,886 / 79 | 4.83 | 0.96 | 753 MB | 3,771 MiB | 372 W |

The crown alone flew once (the second round was cut to three flights by the clock), so its 25.49 ms
is one flight's; the other three sides repeat within 0.3 ms, and the census is the same in both
rounds, frame for frame.

**What it says.** *The coarse rung now costs what the ribbons' did*: 40,014 visible coarse pairs
against the ribbons' 34,886 (G255's 131,912), `clas` 1.26 ms against 0.97 (3.33), and the frame falls
6.5 to 6.7 ms from G255's in the rounds (8.0 in these flights), which is the coarse rung's share measured by difference (the two cooks differ in
that rung alone). **What is left is the near band**: 20,383 near pairs against the ribbons' 6,815,
and the primary rays (`trace`) 11.9 to 12.5 ms against 4.4 to 4.5 in the three rounds below (14.4
against 4.8 in these single flights), so the crown candidate still costs 9.2 to 9.4 ms over the
ribbons where the stand fills the view. **The shared base is slower, not faster**: it takes
the near pairs from 20,383 to 14,413 and the patch's clusters from 868 to 527, but the primary rays
cost 5.4 to 5.9 ms more in both of its flights. A cluster of a shared base holds twice the
triangles in about twice the volume, so each box a ray enters is larger and holds more of the fans;
that is the likely reading, not isolated. Fewer clusters is not a cheaper trace here, so
`shared_base` stays off and the candidate recipe (`tall-sod-crown.flora.json`) names `coarse_crown`
alone.

**Seen** (the walker's captures, opened; a screen, not the judge): the stand with height to the far
slope as G255's, and **a step where the near band ends**, about 4 m out: past it the crowns' blades
read darker and taller than the near leaves at a walker's grazing view (the fit holds the cover from
30°, not from a few degrees), and the lighter blotches of G257. From above, the 1 m seams of G257.
The crown's blade (as G255's shoot's) stands on its first leaf's axis, the most upright of the crown's
leaves (no droop), which may be part of why it reads taller. The near band's cost and this step are
row G258; why the shared base slows the trace, and its attributes at the shared edge, row G259.

**Three interleaved rounds** (2026-12-03, the same cooks, a later build of the same sward code on
the 2026-12-03 main, its own derived-data root warmed by one load first; the flights above, rounds
in the order ribbons, slivers, crown; crown, slivers, ribbons; ribbons, slivers, crown; others' CPU
22 to 75 % at the flights' ends, other rows' builds beside, so upper bounds; board power as above):

| Side | Frame ms, median, rounds 1 / 2 / 3 | Frame ms, p95 | `trace` | `clas` | `resolve` | Board power, W |
|---|---|---|---|---|---|---|
| ribbons | 13.74 / 13.28 / 13.54 | 14.52 / 14.41 / 14.30 | 4.46 / 4.44 / 4.46 | 0.93 | 5.06 / 4.96 / 4.97 | 385 / 396 / 389 |
| G255 slivers | 29.49 / 29.27 / 29.49 | 31.54 / 30.91 / 30.80 | 16.15 / 15.43 / 16.14 | 3.08–3.10 | 5.30 / 5.31 / 5.38 | 414 / 426 / 413 |
| a sliver a crown | **22.94 / 22.72 / 22.79** | 24.21 / 24.16 / 24.46 | 12.47 / 11.88 / 12.48 | 1.24 | 5.22 / 5.13 / 5.13 | 403 / 414 / 404 |

The census is the rounds above's, frame for frame. The crown takes 6.5 to 6.7 ms and 9 to 12 W
off G255's slivers in every round and costs 9.2 to 9.4 ms and 15 to 18 W over the ribbons, most of
it in the primary rays (`trace` +7.4 to 8.0 ms over the ribbons'), which the near band's 20,383
pairs against 6,815 hold (G258). **The title is not met**: the coarse rung costs what the
ribbons' did, the frame does not.

### A coarse blade on a leaf drawn from its crown (G258)

Built 2026-12-24 and seen in no picture yet; the figures are worked by hand but where one is said to be
the solved patch's. **It changes a form that is itself off**: `coarse_crown` and `sliver` are off by default, so
this makes the cheaper form fit to use and speeds up no recipe drawn today.

**Where the row's two halves stand.** Its figures (20,383 near pairs, `trace` 11.9 to 12.5 ms) are of
16,384 near leaves a m². The leaf floor has since taken the tall sod's to 4,915 (G265) and 1,536
(G302, 8 mm; [the measures](sward-leaf-floor.md)), so most of what the near band cost over its worth
should be gone, by figures of different nights and no pair flown for it. At 1,536 leaves for 1,377
coarse blades most crowns keep one leaf, whose blade is that leaf, so there the step has little left
to come from. It stays where a crown keeps several: a floor of 2.5 mm (3.3 leaves a blade), the short
sod at 5 mm, a broad species, `species_width`.

**The step, by hand.** Without a species' habit a leaf leans 0.2 to 1.25 and droops 0 to 0.65 by its
rank in the shoot. For four ranks at the mean lean the tip stands at 0.92, 0.74, 0.50 and 0.27 of the
leaf's length and reaches 0.35, 0.58, 0.75 and 0.84 of it. The crown's blade took the first. Before
the fit, and with none hiding another, it shows this over what the near leaves show:

| Elevation | On the first leaf | On the leaves' mean axis | On a drawn leaf |
|---|---|---|---|
| level | 1.51 | 1.00 | 1 |
| 22° (where the band ends, 4.2 m off at 1.7 m) | 1.31 | 0.93 | 1 |
| 30° (the fit's) | 1.17 | 0.89 | 1 |
| from above | 0.55 | 1.00 | 1 |

The solved patch agrees (red fescue, 16,384 leaves and 1,131 blades a m², unfitted): on the first leaf
1.51, 1.32, 1.18 and 0.55, on a drawn leaf 0.99 to 1.00 at each, its tallest blade at 0.99 of the near
leaves' top. The fit scales one width for the patch until 30° agrees, so the first leaf's blade is left
at 1.29 of the near leaves level, 1.12 at 22° and 0.47 from above: taller and fuller at a walker's
eye, as was seen.

**The mean axis there is the leaves' mean rise with their mean reach**, headed as the first leaf is.
A vector mean of a crown's axes would be worse: the ranks stand opposite and the shoots turn freely,
so its reach all but cancels and it would show almost nothing from above.

**The lever.** Of the row's, the blade's axis: it adds no triangle to an uncut stand (in a mown one a
blade has two or one as its leaf is cut or not) and no blade to any. The row names the mean axis. Its
area is right level and from above, but its tip stands at 0.61 of the leaf's length where the stand's
tallest reach 0.92, so past the band the grass would drop by a third. The blade stands
instead on **one of the leaves it stands for, drawn with a chance in proportion to its width**.
A blade's area across a view is its width times a factor of its axis, so over the draw the mean is the
sum over the leaves at every elevation, and tips stand at every height the near ones do. The price is
the draw's spread, about 1.4 % of a square metre's area at 1,130 blades, and a crown here and there
whose one wide blade lies flat. It is `coarse_drawn_axis`, for a blade a crown or a shoot; the draw is
a hash of the seed and the first leaf, the levels nest by bake group as before, and a cut leaf's blade
ends flat as it does.

**What holds it.** `sward cover: coarse blades on drawn leaves show what the near leaves do`: the key
and the refusal, the near leaves unmoved, each blade ending at the tip of its part's own leaf, the
ranks drawn alike, the top within a tenth, the shown area within 6 % at six elevations (4 % for a
blade a shoot, 10 % for a mown stand) where the first leaf's is over 1.35 level and under 0.7 from
above, a shoot's blade on its first leaf with the field off, and a crown of one leaf unmoved. The
fitted cover at 6° to 60° is a long case beside G256's, not run yet.

**What is still to show.** The step on a card, by [G236's measure](grass-sward.md#the-measure): the
strip at the first hand-off's distance with the near rung and then the coarse one, for its coverage
ratio, ΔE*ab and top edge, with the field off and on, in a recipe whose crowns keep several leaves. At
3840 × 2160 a metre at 4.2 m is 494 pixels, so the 0.31 of a leaf's length between the two tips is
some 45 pixels of a 0.3 m leaf, and a coverage ratio of 1.12 against 1 is far over a pixel's edge. And
the owner's eye, which has since called the crown's step "really good" (2026-12-04).

**What stays open in the row.** The cost: the pair that says what the near band costs now, ribbons
against `tall-sod-crown` at the default floor; the near band's extent, which brings the step nearer
as it shrinks and so waits for the step; and triangles a cluster, whose one try was slower (G259).

### A shoot that stands as its species does (G261)

**What was seen** (the forest proof of concept's need 191 (a), 2026-12-03): the short sod and the
short tussock drawn as slivers cover their ground, but at 3 to 15 m each shoot's leaves splay flat
round its base and the meadow reads as star-shaped rosettes. **Why, from the code**: a leaf's axis
is a quadratic from its root, `up (t − droop t²) + heading (lean t²)`, with the outer leaves of a
shoot given lean 0.9–1.25 and droop 0.65 (grass-sward.md calls these appearance choices, not
species mechanics). A sliver is the chord of that axis, so a three-leaf shoot's oldest leaf lies
69–74° from upright and its middle one about 47°, from the ground up: the rosette.

**What was read** (2026-12-03, the fetch tools; status words as above):

| Species | Stance | Source | Status |
|---|---|---|---|
| mat-grass | tufts "stiff, dense"; sheath "coriaceous, strongly ribbed"; blade 6–18 cm, tightly involute, hard, "spreading at right angles to sheath at maturity" | *Flora of New Zealand* V (2000), Gramineae, *Nardus stricta*, Manaaki Whenua – Landcare Research | read |
| red fescue | the flag (topmost) leaf "held upright, or at less than a 45 degree angle out from the stem" | Go Botany, *Festuca rubra*, Native Plant Trust | read |
| red fescue | blades "erect, stiffish or more or less lax" | *Festuca of North America* (DELTA) | excerpt, not used |
| common bent | culms erect or geniculately ascending; blades 1–15 cm × 1–5 mm; no stance given | Kew GrassBase, *Agrostis capillaris* | read |
| forage grasses | a canopy's mean blade angle follows from its height over its blade length (an exponential fit, cocksfoot and tall fescue) | Deckmyn, Nijs and Ceulemans 2000, *J. Exp. Bot.* 51:1467–1470 | excerpt, not used |

No measured leaf angle in degrees was found for any of these species (see "Not read"). **What the
reading gives** is the shape, not a distribution: a grass leaf is a sheath that stands with the
shoot and a blade that leaves it at the collar; the young leaf stands, and the mature one spreads,
to a right angle in mat-grass, whose blade is hard and does not bend. Red fescue's 45° is **the
flag leaf's**, the flowering culm's topmost, measured out from the stem: it bounds no vegetative
leaf, and nothing read gives one. Nothing read has a leaf leaving the ground flat.

**Built** (`engine.flora.Sward` version 6, `species_habit`, off, left out of the canonical text when
off, so no recipe that does not name it moves a key or a byte): each leaf rises straight up its
sheath for a share of its axis, then its blade leaves at an angle from upright that runs from the
species' youngest leaf's to its oldest's over the leaf's rank in its shoot, spread by ±8° (the draw
the lean took, so every other choice of the leaf stays the one it had), and droops by its own share
(`SwardHabit` in `sward.cpp`). The axis is still scaled to the leaf's length, so the leaf area and
the cover stay; the sheath is drawn as the leaf's own width.

| Species | Sheath, share of the leaf | Youngest / oldest blade from upright | Oldest's droop | From |
|---|---|---|---|---|
| red fescue | 0.25 (chosen) | 5° / 40° (chosen) | 0.15 (chosen) | chosen: the 45° read is the flag leaf's to its stem; with ±8° and the droop the oldest blade leaves its collar at 37° to 55° (46° at the mean) |
| bent | 0.25 (chosen) | 5° / 40° | 0.15 (chosen) | no stance read: red fescue's, the fine-leaved sod grass of the same communities (chosen) |
| mat-grass | 0.30 (chosen) | 10° / 80° | 0 | the right angle read, held off the ground; hard, so no droop |

Any other species is refused by name, since nothing was read for it. The flora case `sward habit: a
shoot's leaves stand on its sheath at their species' angles` holds the key rule and the refusal,
and, on the meadow's short sod as slivers, that today's oldest leaves all lie over 60° from upright
and with the habit every leaf's chord from its root under 45° (the youngest's under 15°, the
oldest's median between 20° and 40°, so a shoot standing straight up fails), and that mat-grass's
oldest lie past 45° and its youngest under 20°. Nothing holds the droop; the chord from the root
includes the sheath, so the case holds the habit's shape and not the collar's angle itself. The candidate recipe is
`content/test-scenes/meadow/short-sod-habit.flora.json`: the short sod (bent) at 16,384 slivers a
m² with a coarse sliver a crown and its habit. Whether it reads as grass at walking height is the
owner's eye (below); its cost is G256's (the same triangles: only the axes move).

**One flight each, not a measurement** (2026-12-04, the build of the same sward code, the owner's
settings as above, one flight a side, not interleaved; others' CPU 26 to 60 %): the short sod with
its habit 14.78 ms median frame over 218,095 visible pairs, the same recipe without the habit 15.42 ms
over 219,671. **Seen** (the walker's captures, opened; a screen, not the judge): with the habit, a
short, fine, upright sward and no rosettes; without it, a sward that from a walker's height also
reads fine and covers its ground, its splay showing as a flatter, lower texture rather than stars at
that distance. G257's lighter blotches, sharp-edged, read the more for the sward being short.

**For the owner's eye.** Cook the short sod with its habit (about five minutes), then stand where
the flights stood, at a walker's eye at (6, 1.7, 8) on the field east of the trail looking to
(0, 0.3, −12), and walk into the stand 3 to 15 m:

    <repo>\tools\sward-cook.ps1 -Preset msvc-release -Variants 4 -Out $env:ENGINE_LOCAL_ROOT\sward\g261-habit `
      -Recipe <repo>\content\test-scenes\meadow\short-sod-habit.flora.json
    engine-view --scene $env:ENGINE_LOCAL_ROOT\sward\g261-habit\scene.json --ddc $env:ENGINE_LOCAL_ROOT\sward\g261-ddc `
      --materials <a material pack with its generated sets> --terrain-far 0 --time-of-day 15 --time-rate 0 `
      --width 3840 --height 2160 --raster rt --shadows rt --tunable renderer.gi.mode=bounce `
      --tunable renderer.gi.guide=true --tunable renderer.gi.memory=true `
      --tunable renderer.reconstruction.accumulation=on --tunable renderer.shadow.micromaps=true `
      --tunable renderer.flora.motion=true

To see what it replaces, cook a copy of the recipe with `"species_habit": true` taken out under
another `-Out`. The flights ran exactly this, offscreen with `--audio off`, a held camera path,
`--benchmark` and `--capture`, from a copy of the executables with no repository above them and
every root named: exit 0, the captures opened. G255's and G256's commands above still stand for
the tall sod.

## 7. Light through a blade

Roadmap G237 (batch 84, 2026-12-03), the first row of section 5's plan; with it R267, the early
compile's facts. A grass leaf lit from behind glows; until this row a sward's blade declared no
foliage optics (its material `"blade"` is no row of `kit.h`'s table of parts that transmit) and drew
as a sheet lit from its front alone.

**What was read, and the number chosen.** The engine's foliage optics state transmission as a share of
what the sheet reflects (R164, [foliage lit from both sides](foliage-two-sided-light.md)), one share
for all three channels. Majasalmi and Bright 2019 (*Geosci. Model Dev.* 12:3923–3938, CC BY 4.0, read
as HTML) reduced the Lopex93 and Angers libraries to visible (400–700 nm) means by plant functional
type: leaf reflectance 0.04 for arctic C3 grasses, 0.05 for C3 grasses, 0.07 for C4 grasses, 0.08 for
crops (maize and wheat among the crops), only 3 of 42 grass or crop species reaching 0.11; crop leaf
transmittance 0.05, 0.63 of the crops' reflectance; grass leaf transmittance **not measured** there,
taken as the crops' (0.05), 1.0 of a C3 grass's reflectance (0.71 of a C4 grass's, 1.25 of an arctic
C3 grass's). The same paper's broadleaf means give the
0.55–0.75 R164 read. Lee and Na 2025 (arXiv 2512.17132, a full-wave model, not a measurement) find a
monocot leaf transmits more green than a dicot's, thinner and with fewer air gaps. **So a grass blade
transmits 0.63 to 1.0 of what it reflects in the visible (1.25 for the arctic grasses, whose
reflectance is the lowest), and the engine takes 0.8**
(`geometry::k_grass_blade_transmission`), the middle of the temperate range and the broadleaf's own rule
(`kit.h`'s `k_leaf_transmission`): no read source puts a grass blade below a broadleaf. The reflectances
agree with the blade's own albedo, which G141 grounded separately (`k_sward_leaf_albedo`, a mean of
0.07). **Not read as numbers**: a grass leaf's transmittance by band (the green peak's against the red
and blue), by species, and by a leaf's age (a soybean's young leaves reflect more in the visible than
its old, Woolley 1971, an abstract; a yellowing leaf reflects and transmits more as its chlorophyll
goes, a review's sentence). Those wait for the Lopex93 or Angers spectra themselves, whose licences
were not read, or a grass library: row G262.

**The form: the declaration, read at the load, behind one switch.** A cooked sward container's
materials carry no optics, the forest staging's and the meadow's alike, so the blade's transmission is
given at the load and no cooked byte moves (`k_sward_version` stays 9): with
`renderer.sward.transmission` on, a container whose generator section names the sward species has
each two-sided material that declares no optics of its own (the near blades, the coarse ribbons, the
clump cards, which keep the blades' look across the hand-off) take 0.8
(`geometry::flora_blade_transmission`, beside the species catalogue, which the renderer reads without
the flora capability). From there it is the trees' leaves' path: the foliage byte of the material's
flags word, the resolve's foliage functions, the traced hit's shading and the bounce's. Off, the default,
a load is the bytes it was. A tuft's blade, the wetland plants and the meadow's herbs are not the
sward's species and keep what their containers say (a herb's leaves transmit already, `kit.h`).

**The species test is a trial's stand-in, not the finished shape.** A renderer feature keys on what
an asset declares, never on which generator made it; the load's test of the generator section's kind
is how a trial behind a switch gives the blade its optics without moving a cooked byte. So under the
switch a material that declares its own optics is never overridden, and a two-sided thin part that
declares none and is not the sward's (a tuft's blade, a wetland plant's, a glTF leaf with no
`KHR_materials_diffuse_transmission`) gets nothing. **The finished shape is the cooked material
declaring its own transmission**: a `blade` row in `kit.h`'s table of parts that transmit, so a sward's
containers carry 0.8 in their alpha word as a leaf's do and the load and the early compile read a
declaration and no kind. That moves `k_sward_version` and rebuilds every cooked sward, the forest
staging's included, which is why it was not done in the night the trial landed; when the owner takes
the blade's light, that change replaces the kind test and the switch together (row G237's open item).

**The early compile knows it.** A scene whose only foliage is a sward compiles the foliage variant with
the switch on; the early compile's worker reads a container's generator section (at most 256 bytes)
with its material records while the switch is on, and asks the one function the load asks, so the two
cannot disagree (`early_pipelines_tests.cpp`, "a sward's blades are the early compile's foliage when
they transmit", by counts off the device; "a sward's scene compiles the variant its blades draw, once"
on it, switch off and on). A sward handed as a recipe or named as a generator's file is still guessed
from the flora generator's word, which says no foliage: one compile more under the switch, never a wrong
picture.

**R267, the stochastic module both ways round.** On the meadow the worker started
`..._stochastic` because a world placement counted as a scene that generates meshes, which is read as
reaching the pack's stochastic roles, though the sward placement places built containers whose own
words the worker reads. On `ground-by-place` with an oak and a boulder its entry samples `Stochastic`,
the worker passed the boulder's generator file over once the oak had said foliage, and the scene's
word over it with it, so it started the plain module. Since R267 a placement generates only where its
tiles hand meshes, a generator's file the scene names counts as a generated mesh as a handed recipe
does, and a file the scene's entry samples or projects is never passed over. A wrong guess's line now
names the module's facts that differed ("differs in module, stochastic"), not only that the module did.
On the meadow, batch 83's gated `engine-view` started `..._stochastic` and drew the plain module on
all three of its loads ("differs in module, hash"); this row's took the early pipeline on all eleven
(mismatched 0). `ground-by-place` is held by the counts alone: its oak and boulder are not committed.

**What it costs and how it looks** (2026-12-03 and 04, msvc-release on the RTX 5090, a busy machine:
the quiet gate was never met, other processes 46–68 % of the CPU, so every number is an upper bound).
The meadow cooked by `tools/sward-cook.ps1` (one variant), the owner's settings with `--terrain-far 0
--time-of-day 15 --time-rate 0`, the meadow's camera path flown three times a flight and the last two
read, `ENGINE_PIPELINE_STATISTICS=1` on both sides; three pairs, off then on:

| Pair | Frame median, ms | Traced primaries, ms | Resolve, ms | Board, W |
|---|---|---|---|---|
| a | 21.72 → 21.93 | 9.41 → 9.04 | 5.87 → 5.85 | 351 → 353 |
| b | 21.49 → 22.95 | 9.14 → 10.68 | 5.76 → 5.96 | 351 → 376 |
| c | 21.72 → 22.98 | 9.21 → 10.70 | 5.87 → 5.91 | 349 → 377 |

The resolve's fragment stage is 168 registers on both sides: the same pipeline, since the meadow's
birches already make the scene foliage. The resolve moves by 0.0 to 0.2 ms; the growth is in the
traced pass, in two pairs of three and there only from the path's second flight on (its first flight
read 9.14 and 9.36 ms on), so it is not yet a cost to quote: a quiet pair and the reason are row R313.
The picture moves a great deal: a still at 15:00 off against on, FLIP mean 0.15 (the blades' shaded
sides take light); low behind the grass at 18:00, FLIP mean 0.48, the blades' backs from near black to
a lit green. Off draws what main draws within main's own run-to-run spread at that still (PSNR 67.8
against main's 68.3 between two of its own runs; neither binary is byte-stable there).

## 8. A near blade no finer than the eye can hold (G265)

Roadmap G265 (batch 85, 2026-12-05). **The owner's words** (2026-12-04, walking G256's
`tall-sod-crown` at 3840 × 2160 and the owner's settings): "the grass is far too fine, close up it
looks like random static, at a distance it looks ok, but the close LOD while it might be physically
correct, in a game would be unusable. i guess that falls into the same category as real world
distances for a large open world game"; and of G261's `short-sod-habit` at standing height, "the
absolute smallest blade of grass that will look correct". So the short sod's leaf as drawn is the
floor, and this section measures it, derives every profile's drawn width from it, and builds that.

**The floor, measured.** At 3840 × 2160 and the renderer's 55° vertical field of view the
projection is f = cot 27.5° × 1080 = 2,074.7 px, and a leaf of width w at depth z along the view's
axis is w f / z pixels across (exact for a width parallel to the image plane, anywhere in the
frame). A standing eye (1.7 m) on a level view first sees the ground at 1.7 / tan 27.5° = 3.27 m
(1.92 m for a crouched eye at 1.0 m). The 1.7 m is the eye of the flights' held camera paths; the
walker's own (`walk.h`, 1.65 m) sees the ground at 3.17 m, where the floor below is 1.64 px. A profile's near band ends where its coarse rung's error,
twice its widest leaf (G236), is a pixel: about 2 w_max f.

| Profile | Width, mm (mean) | px at 3.27 m | px at 10 m | Near band ends | Drawn wider by | Drawn mean, mm |
|---|---|---|---|---|---|---|
| bent (the short sod) | 1–4 (2.5) | **1.59** | 0.52 | 16.6 m | 1 | 2.5 |
| red fescue (the tall sod) | 0.5–1 (0.75) | 0.48 | 0.16 | 4.15 m | 10/3 | 2.5 |
| mat-grass (the short tussock) | 0.5–1 (0.75) | 0.48 | 0.16 | 4.15 m | 10/3 | 2.5 |
| wavy hair-grass | 0.3–0.8 (0.55) | 0.35 | 0.11 | 3.32 m | 50/11 | 2.5 |
| tufted hair-grass | 2–5 (3.5) | 2.22 | 0.73 | 20.7 m | 1 | 3.5 |
| perennial ryegrass | 2–6 (4) | 2.54 | 0.83 | 24.9 m | 1 | 4 |
| wood melick | 3–7 (5) | 3.17 | 1.04 | 29.0 m | 1 | 5 |
| timothy | 3–9 (6) | 3.81 | 1.24 | 37.3 m | 1 | 6 |
| tall fescue, cocksfoot | 3–13, 2–14 (8) | 5.08 | 1.66 | 54–58 m | 1 | 8 |

So the floor is **1.59 px**, the short sod's mean leaf where a standing eye first sees the ground at
3840 × 2160, which is **2.5 mm** (`k_sward_leaf_floor_min_mm`). Red fescue's leaf is 0.48 px
there and under half a pixel across its whole near band (to 4.15 m): every near leaf the owner saw
on `tall-sod-crown` was a sub-pixel line some 20 to 40 cm long, which is the static. Bent's is 1.6 px
there and 0.3 px at its band's end, but its leaves are 4 to 9.5 cm long as the meadow grows them:
the floor is stated by width, as the row asks, and the length is the open question below.

**A width in metres, not in pixels.** A sward is cooked once into derived data that is the same
bytes on every machine, keyed by its recipe and never by a display, so the floor is the 2.5 mm the
owner's eye judged at 3840 × 2160 and 55°, fixed for every screen. Another display sees it at
another size: at 1920 × 1080 the floor's leaf is 0.79 px where the ground first shows, at
2560 × 1440 1.06 px, and a wider vertical field of view shrinks it the same way. A floor per
display would be a second cook of each fine sward (a recipe's or a quality tier's choice); it is not
built.

**Checked on one capture** (batch 84's gated `engine-view`, the walked `short-sod-habit`, the
owner's settings, the eye at (6, 1.7, 8) looking to (6, 0, 4), the `ids` channel): 20,546 near
leaves seen whole at 1.95 to 2.54 m in the 460 bottom rows, each one's base width taken as twice
its pixels over its rows (a sliver is a triangle), have a median of **1.31 px** where the geometry
gives 1.34 (bent's 1–4 mm at a random heading, at the median depth 2.26 m): the drawn leaf is its
profile's width to 3 %.

**The design.** A species' measured width stays in its profile, so the grounding does not move. A
profile's leaves are drawn at `sward_drawn_width_scale` times their width, the floor over the
profile's mean or 1 where the mean is at the floor or over it, and one leaf in that many is drawn,
by index (the first, then the first past each multiple of the scale), so **its leaf area holds, and
with it its cover from above** (G255's measure: by the gap law the cover follows the leaf area,
section 6). Thinning by index, not by place, keeps a crown's and a shoot's leaves contiguous and
each drawn leaf the leaf it was (its root, axis, length, hue and age), wider; a shoot's ranks are
taken in turn, so G261's young and old angles are all still drawn. The floor is a mean, so a
widened profile's narrowest leaf is its species' narrowest times the scale (1.67 mm for red
fescue) and its widest 3.33 mm, inside the short sod's 1 to 4. `species_width` (off; left out of
the key when off) draws the species' own width, as a reference.

**The trade, a game's.** The tall sod now draws a third of its leaves at three and a third times a
red fescue leaf's width: a near leaf as wide as a bent leaf, standing for the three to four fine
leaves a real tiller of the same area holds. It is the same kind of trade as a large open world's
shortened distances (the owner's own comparison): the plant's scale gives way to what the eye can
hold at the frame's resolution, the leaf area and cover are the plant's, and the profile keeps the
plant's number for whatever comes to resolve it (a closer camera, a higher resolution).

**Across the hand-off (G236: no new step).** The coarse rung keeps its error, twice the
*species'* widest leaf, so the near leaves hand over where they did (4.15 m for red fescue at
3840 × 2160), and its blade is the summed width of the drawn near leaves it stands for, exactly, so
the switch moves no summed width. Against the rung the owner walked and called "really good", a
crown keeps three or four of its twelve leaves, so its blade is 10/12 or 13.3/12 of its species'
summed width and equal in expectation, and a group a crown reached with no leaf kept loses its
blade (1,479 blades for 1,485 in the floor's case). Only the near side of the step moves, toward
the coarse side: G256's crown blade is about 9 mm (4.5 px at 4.15 m), and its near leaves went from
0.37 px there to 1.2.

**Built** (`k_sward_version` 10, `engine.flora.Sward` version 7). `solve_sward` solves every
leaf as it did and draws the kept ones wider (`sward_leaf_kept`, `sward.cpp`); bent's, tufted
hair-grass's and the broad grasses' geometry is the same (the forms case's short-sod and
tall-tussock pins hold), and the version moves every sward's key, since red fescue's, mat-grass's
and wavy hair-grass's cooked bytes move. Two flora cases hold it, both failing without the change:
`sward floor: no profile's drawn near leaf is finer than the short sod's` (every profile, ribbons
and slivers: the drawn count, every leaf inside the species' range times the scale, the mean at the
floor; exactly three profiles widened) and `sward floor: the tall sod's fewer, wider leaves keep
its leaf area and cover` (the meadow's `tall-sod-crown`: 16,384 near leaves to 4,915, the drawn leaf
area within 3 % and the cover from above within 0.03, the coarse blades no more and nearly as
many); the first also holds each drawn sliver to the species' leaf at its kept index (its tip and
base midpoint, its base the scale times as wide). G255's, G256's and G261's cases draw the species'
widths (`species_width`), their figures being the species' own; G255's two also hold the default
path: leaf area within 3 % and cover within 0.03 of the species' at the ribbons' ceiling, and the
tall sod's slivers covering from four views what the species' did within a tenth, their coarse
blades the near leaves within G255's bounds.

**The meadows' cooks** (`tools/sward-cook.ps1 -Variants 4`, `msvc-release`; the walked
`g256-crown` cook against this row's, a full 1 m patch, the four variants):

| | G256's `tall-sod-crown` | at the floor |
|---|---|---|
| near leaves a full patch | 16,384 | 4,915 |
| triangles, all rungs | 17,950–17,977 | 6,476–6,501 |
| clusters, the full patch (its pairs) | 868–870 | 324–326 |
| drawn leaf area index | 1.8088–1.8110 | 1.8069–1.8144 |
| cover from above | 0.647–0.650 | 0.658–0.662 |
| one full patch's container | 4.12 MB | 2.08–2.09 MB |
| cook, sixteen patches with bakes | 680 s (G256's) | 440 s |

The short sod (`short-sod-habit`, bent) is not re-cooked: its geometry does not move (the forms
pin), only its key.

**What it costs** (2026-12-05, `msvc-release` on the RTX 5090 under the GPU lock, **not quiet**:
others' CPU 19 to 74 % across the flights' start and end readings, so every figure is an upper bound;
G256's walked cook with the gated binaries against this row's cook with its own, flown old, new,
new, old, old from 03:43 to 04:23 and the last new at 06:36; the owner's settings above, the
walker's held path at (6, 1.7, 8), three runs of 20 s a flight, medians over the last two; watts
the board's mean with the card over half busy):

| | G256's `tall-sod-crown` | at the floor |
|---|---|---|
| frame, median of the flights | 22.224 ms (22.140, 22.224, 22.358) | 16.262 ms (16.255, 16.262, 16.453) |
| primary rays (`trace`) | 12.35 ms | 7.27 ms |
| resolve | 5.04 ms (5.04, 5.04, 5.12) | 4.90 ms (4.90, 4.90, 4.91) |
| ray structures (`rt`, `clas`) | 1.69, 1.23 ms | 1.38, 1.00 ms |
| visible pairs | 60,594 | 50,192 |
| board | 397 W | 377 W |

A quarter of the frame, nearly all of it in the primary rays: a third as many near leaves is a third
as many thin triangles for a ray to pass through before it meets one, and the ground between them is
the same. Each new flight against the old one nearest it in time (new 1 and old 1, new 2 and old 2,
the 06:36 flight and old 3) gives 5.96, 5.69 and 6.10 ms.

**Seen** (the captures, a screen and not the judge): standing, G256's near band under about 4 m
is a smear and the floor's shows separate leaves, the two alike beyond it; crouched at (6, 1.0, 8)
looking to (5, 0.1, 5.5), the floor's leaves stand apart over visible ground where G256's are a
haze.

**For the owner's eye.** Cook the tall sod at the floor (about seven minutes), then stand where
G256's flights stood, at a walker's eye at (6, 1.7, 8) on the field east of the trail looking to
(0, 0.3, −12), crouch to (6, 1.0, 8) looking at the ground at (5, 0.1, 5.5), and walk into the
stand 3 to 15 m:

    <repo>\tools\sward-cook.ps1 -Preset msvc-release -Variants 4 -Out $env:ENGINE_LOCAL_ROOT\sward\g265-crown `
      -Recipe <repo>\content\test-scenes\meadow\tall-sod-crown.flora.json
    engine-view --scene $env:ENGINE_LOCAL_ROOT\sward\g265-crown\scene.json --ddc $env:ENGINE_LOCAL_ROOT\sward\g265-ddc `
      --materials $env:ENGINE_LOCAL_ROOT\staging\v41\materials-b69 --terrain-far 0 --time-of-day 15 --time-rate 0 `
      --width 3840 --height 2160 --raster rt --shadows rt --tunable renderer.gi.mode=bounce `
      --tunable renderer.gi.guide=true --tunable renderer.gi.memory=true `
      --tunable renderer.reconstruction.accumulation=on --tunable renderer.shadow.micromaps=true `
      --tunable renderer.flora.motion=true

What it replaces is G256's `g256-crown` cook and command above, unchanged. G256's walked cook
draws as it did with the binaries it was walked with; cooked again with this row's code it takes
the floor too, so to see the species' own widths with this code, cook a copy of the recipe with
`"species_width": true` added under another `-Out`. These lines were run offscreen first (with
`--audio off`, the held camera paths and `--capture`), from executables with no repository above
them.

**Open.** The floor is by width; bent's leaves are short, and a long fine leaf may read as static
for its length too (row G271 proposes it, after the owner's walk).

## 9. A lawn of several kinds (G238)

**Row** G238, 2026-12-16: a lawn's kinds as profiles, and a seed mix of up to four of them in one
sward, at today's densities and band. Section 2 holds the mixes, the mowing heights and the
counts read before; this section adds what a profile needs, read the same way (status words as
there). Several floras refused the fetch (Flora of North America, PlantNET's eFlora, Kew GrassBase,
eFloras' Flora of China): their figures are named only where a search returned them, as excerpts,
and none is pinned.

### The kinds, read

| Kind | Leaf, length × width | Section | Habit | Colour | Source | Status |
|---|---|---|---|---|---|---|
| Kentucky bluegrass (*Poa pratensis*) | 5–30 cm; 0.4–4.5 mm (ssp. *pratensis* basal 1.5–4) | flat or folded; folded in the bud; tip boat-shaped, creased, two clear lines by the midrib | rhizomes | "dark green" | Go Botany; NC State TurfFiles | read |
| the same | (1.5–)10–20(–35) cm × (1.5–)2–4 mm, "flat or folded" | | loose tufts from slender rhizomes | "soft, bright green to greyish green" | Flora of New Zealand V (2000) | read |
| Creeping bentgrass (*Agrostis stolonifera*) | 2–10 cm × 2–5 mm | flat, "slightly folded or rolled inwards"; rolled in the bud; upper surface ridged | stolons | not stated | Go Botany; NC State TurfFiles | read |
| Chewings fescue (*Festuca rubra* ssp. *commutata*) | the species: (2–)10(–25) cm × 0.3–0.7 mm | "elliptic to rounded or regularly hexagonal" (rolled); folded in the bud; "bristle-like with whitish cast" | caespitose, no rhizomes (the subspecies) | not stated | Flora of New Zealand V; NC State TurfFiles (fine fescues) | read |
| Hard fescue (*Festuca trachyphylla*) | 8–30 cm, plicate, 0.4–0.6 mm wide, 0.75–1.15 mm deep, "stiffish (hard)" | folded (plicate) | densely tufted, no rhizomes | "yellowish green or bluish gray green or deep green (sometimes glaucous)" | Aiken, Dallwitz, McJannet and Consaul, *Festuca of North America* (DELTA) | read |
| Annual bluegrass (*Poa annua*) | 1–10 cm × 1–6 mm | flat, slightly folded or rolled | tufted | Flora of China "light to dark green" | Go Botany; Flora of China | read; excerpt |
| Perennial ryegrass (the table's) | 2–5 mm | folded in the bud; lower surface "smooth and glossy" | bunch | "bright green" | NC State TurfFiles | read |

**The seed's weight and its count.** A label gives each kind's share by weight (Penn State, read:
"Percent by weight of pure seed"). Perennial ryegrass has about 250,000 seeds a pound and Kentucky
bluegrass about 1.5 million, and "PRG should not make up more than 20% of the mixture unless you
want predominately a PRG stand" (Cornell, [Safe Sports Fields](https://safesportsfields.cals.cornell.edu/?p=144),
read; its own example, 70 % ryegrass and 30 % bluegrass by weight "a 50:50 mix", does not follow
from its counts, which give 28:72 by seed). Bluegrass at 2.2 million a pound, tall fescue 225,000 and
creeping bentgrass 7 to 7.9 million are Michigan State and UMass tables seen as search excerpts;
no fine fescue count was read. **So a label's shares are not the stand's**: by seed, Guelph's 60/20
bluegrass to ryegrass is 18 to 1 at Cornell's counts, and the ryegrass, which establishes fastest, is
the one the extension pages hold down. No count of an established lawn's composition by kind was read.

**Tillers by mowing height.** Mowing lower within a kind's range raises its shoots and makes its
leaves finer and flatter, and below its range thins it (section 2; Razmjoo and others 1995 and
Sheffer and others 1978 seen only as excerpts: 43 bluegrass cultivars densest near a 25 mm cut, 24 %
fewer shoots at 10 mm, leaves more horizontal as the cut falls). No count a square metre for a
bluegrass or fescue lawn was read, so the drawn densities stay the recipe's.

**The cut tip.** A mown leaf ends square at the cut (the solve's `clip_blade`, unchanged). That a
ryegrass tip frays to a whitish end under a dull mower is common advice that no source read states;
its colour waits on section 41 being read (G245).

### The choices

- **Five profiles**, appended to `k_profiles` so no existing one moves: `kentucky_bluegrass` 5–30 cm ×
  2–4 mm (Go Botany's length; NC State's width, Flora of New Zealand's usual); `creeping_bentgrass`
  2–10 cm × 2–5 mm; `chewings_fescue` 2–25 cm × 0.3–0.7 mm (the species', as Flora of New Zealand
  gives it); `hard_fescue` 8–30 cm × 0.4–0.6 mm (the plicate width, as red fescue's profile takes the
  rolled one); `annual_bluegrass` 1–10 cm × 1–6 mm. No tiller count is pinned (the counts read are a
  green's and a red fescue amenity lawn's, both excerpts or abstracts). The section, the colour and
  the habit stay on this page: at the floor every lawn kind is drawn wider than its own leaf
  (below), so the section has nothing to draw yet, and the colour has no reader until G245.
- **A mix is shares of crowns** (`Sward.mix`, up to three kinds beside `species`, the lead taking what
  they leave): a crown is one plant of one kind, so the shares are of shoots, not of seed by weight
  and not of area; a recipe taken from a label converts by the counts above or, lacking them, takes
  the label's figures as the stand's and says so (the lawn recipes in `content/test-scenes/lawn/` do,
  **chosen**). Each kind's crowns are its share rounded down and the rest to the largest remainders,
  so a patch holds its shares to one crown (a draw a crown would miss by a few at 64 crowns: a
  standard deviation of 3.2 crowns at a fifth), dealt by a shuffle in a stream of its own. A crown of
  the sod layout at clumpiness 0 spreads its shoots over its own square of the patch (an eighth of a
  metre across at 64 crowns), which stands for a rhizomatous kind's patch; a bunch kind's crown is a
  tuft at the recipe's clumpiness. A tussock with a mix is refused (G299's crowns are another row's).
- **Each kind draws its own leaf**: its length and width ranges, its own widening against the
  recipe's floor (one leaf in its own `widen`, counted along its own leaves, so each kind's leaf area
  and cover hold), and its stance where `species_habit` is on and its habit was read. The floor's rule
  reads the lead's height (a lawn's is its cut). The levels' errors are the kinds' widest and longest
  leaves at their shares (with no mix the lead's, as before), so the near band ends where the mix's
  mean leaf would hand over; a kind wider than the mean steps a little coarser (below). The far
  forms' size (the cards' feature and texel, the ground's height image) is the longest kind's.
- **A share** is a decimal of at most two places in practice: the shares beside the lead may sum to
  0.99, held with a millionth of slack, since three f32s miss their decimals by under 1e-7 together
  (0.33 three times sums to 0.99000004 as f32s). Held to one crown, a share is coarse in a small
  patch: within 1/64 at 64 crowns, 1/16 at 16, so the sports mix's 5 % of annual bluegrass is 3 crowns
  of 64.
- **The far form**: the cards are baked from every kind's drawn leaves in each bake group, so the card
  is the mix as drawn; the ground's undrawn leaves are drawn kind by kind at the shares, and its height
  image is scaled to the longest kind. The far colour is the canopy's, the same for every kind, until
  G245 gives a kind its colour.

**What a mown height does to each kind.** One cut for all (one mower): every leaf longer than it ends
square at it, and a kind whose leaves are shorter keeps its pointed tips among the cut ones
(bentgrass at 2 cm and annual bluegrass at 1 cm, under a 7.5 cm cut, for much of their range). At the
engine's floor a cut lawn is short, so every kind is drawn at 5 mm: bluegrass 5/3 times its mean,
ryegrass 1.25, the fine fescues 6.7 to 10. **So in a drawn mix the kinds differ by their number of
drawn leaves, their lengths under the cut and their stance, not by width**, and the fine fescue of a
Guelph lawn is a few wide leaves in the near picture (32 of 563, holding its leaf area); the kinds'
widths show only with `species_width` or a lower `leaf_floor_mm`, which is G246's question.

**The cost, worked by hand.** A lawn cut at 7.5 cm, 1,024 leaves a square metre, 16 to a crown, three
segments (`content/test-scenes/lawn/`): a ribbon the cut reaches is 6 triangles near and 4 coarse, 8
and 6 vertices, one that leans under the cut 5 and 3, 7 and 5, and the cards at most 96 triangles and
192 vertices a patch. The hand count took every drawn leaf as cut; the first build (2026-12-17) found
74 of bluegrass's 614 and 107 of Guelph's 563 leaning under 7.5 cm, so the triangles below are the
solve's and the vertices the cooked container's (`engine-content info`, its clusters' own).

| Patch | Leaves drawn | Triangles (near + coarse + cards) | Vertices | Index bytes |
|---|---|---|---|---|
| bluegrass alone | 614 (one in 5/3) | 3,610 + 2,382 + 96 = 6,088 | 8,705 | 73,056 |
| Guelph's 60/20/20 | 365 + 166 + 32 = 563 | 3,271 + 2,145 + 96 = 5,512 | 7,922 | 66,144 |

A patch of the mix is 9 % fewer triangles than one of its lead alone, because each kind keeps its own
share of the leaf area at the floor; a mix is one mesh, where three kinds as families would be three
of them. Every vertex keeps its rows (a position on the 16-bit grid, 6 bytes, the four bytes of
section 41 and the motion rows). The cooked containers (`engine-content flora`, 2026-12-17) are
1,051,444 bytes for bluegrass and 980,264 for Guelph's, 0.93 of it, of which the geometry is 403,703
and 368,806 (0.91) and the two 1536 × 512 card images the rest. `sward mix: the lawn recipes cost
what the page works by hand` pins the four recipes' triangles and both rows' leaves.

**A lawn is not a patch.** The near rung hands over where its coarse rung's error is a pixel, about
2 w f for an error of 2 w (section 8's table, f = 2,074.7 px at 3840 × 2160), and the near band costs
the frame what its area does. Had a mix's error been its widest kind's, Guelph's ryegrass (6 mm)
would carry the whole near band from bluegrass's 16.6 m to 24.9 m, 2.25 times the area. Worked for a
standing eye (the ground from 3.27 m, a horizontal field of 85.5°, so a band from r1 to r2 is about
0.746 (r2² − r1²) m²), with the coarse rung out to the cards' 25 m:

| Lawn | Near band ends | Near m² × triangles | Coarse m² × triangles | In view |
|---|---|---|---|---|
| bluegrass alone (4 mm) | 16.6 m | 198 × 3,610 = 0.71 M | 261 × 2,382 = 0.62 M | 1.34 M |
| Guelph's, the widest kind's band (6 mm) | 24.9 m | 455 × 3,271 = 1.49 M | 4 × 2,145 = 0.01 M | 1.50 M |
| Guelph's, the shares' mean (3.8 mm, **built**) | 15.8 m | 178 × 3,271 = 0.58 M | 281 × 2,145 = 0.60 M | 1.18 M |

So the widest kind's band would cost the lawn 12 % more triangles than bluegrass alone, and twice the
near band's, which is the cost G258 measured (the near band's pairs, not the coarse rung's). The
built band is the shares' mean widest leaf (`Sward.mix`'s kinds, 0.6 × 4 + 0.2 × 6 + 0.2 × 1 =
3.8 mm), 11 % under bluegrass alone (the patches' triangles the first build's, above); the price
is that a kind wider than the mean steps coarser at the hand-off: Guelph's ryegrass is 1.6 px
across at 15.8 m where alone it steps at 1, a fifth of the shoots. The sports mix's band is 4.4 mm
(18.3 m), the shaded mix's 2.4 mm (10.0 m), where chewings alone would end at 2.9 m. The cards'
error is the shares' mean longest leaf the same way (Guelph's 0.30 m, bluegrass's own). These are
triangles: what the frame pays is pairs and the trace, a flight's to measure (G246's).

### What it does not do

The kinds' colour (G245's reader is written, section 10; the cook gives every kind the same bytes'
range), clover and the lawn's weeds as parts (G244), a lawn's density and its own band (G246), the
turf surface past the blades (G239), and the lawn on a mesh (G229).

## 10. The vertex's own shade (G245)

Roadmap G245 (2026-12-22), **built, its cases with no device green, not yet drawn or looked at**: no
number below is a measurement of a picture. The cook has stored a sward vertex's occlusion, hue and age since G90
(section 41, four bytes a vertex, the thickness the fourth) and no shader read them, so every blade
of a kind was one flat tone, its base as bright under the sky as its tip. Behind
`renderer.sward.vertex_shade` (off) the resolve reads the three.

**What decides is the record.** The load keeps a container's section 41 whatever made it, a mesh
without one is neutral, and a neutral record (all the sky, the material's own chlorophyll, live)
returns the pixel's bytes unchanged. Nothing asks for a species or a generator.

**A scene streamed in pages carries them in its pages** (G313, built 2026-12-24, not yet drawn on a
card). A whole scene's records are laid out by scene-wide vertex, and the streamer rewrites a resident
cluster's vertices to its page's slot of the pool, so a streamed scene's are laid out by pool vertex
and arrive with the page ([renderer](../subsystems/renderer.md#a-page-carries-its-vertices-shade)).

**The occlusion is the sky's and the bounce's, never the sun's.** The byte is `89 + 166 · arc`, 0.35
at the root to 1 at the tip. It multiplies the indirect light where a material's occlusion map does;
the sun keeps its own law ([the canopy's attenuation](grass-shadows-g249.md#12-the-canopys-own-attenuation-g250)),
the lamps theirs. Against that law's own canopy (the gap law at χ = 0.5, weighted by the cosine over
the hemisphere), the share of a uniform sky left at a depth of the leaf area:

| Leaf area above | L = 1.5 | L = 2 | L = 2.5 | L = 4 | the byte |
|---|---:|---:|---:|---:|---:|
| 0 (the tip) | 1 | 1 | 1 | 1 | 1 |
| ¼ | 0.731 | 0.667 | 0.611 | 0.477 | 0.837 |
| ½ | 0.561 | 0.477 | 0.409 | 0.267 | 0.675 |
| ¾ | 0.442 | 0.353 | 0.286 | 0.159 | 0.512 |
| 1 (the root) | 0.353 | 0.267 | 0.205 | 0.099 | 0.349 |

So the byte is the thinnest form's canopy at its root (darker by 0.004) and lighter than every
form's elsewhere: a dense form's base is still too bright under the sky, which a cook by leaf area
would mend and this row does not. The table reads the arc as the depth of leaf area, as section 12
of that page does.

**It fades with distance**, whole to half of the distance where the near blades begin to hand over
to the cards and gone at that distance (10.5 m and 21 m at the default band). The end is the
hand-off's because the cards are baked without the occlusion, so a blade that arrives with none
leaves the step between the two levels as it was; the start is **chosen**: an 8 mm blade is about a
pixel wide at 16.6 m at 2160 lines, and a gradient along a blade finer than a pixel is noise. The
hue and the age do not fade.

**Whose distance that is.** An instance with a hand-off role, near or far, carries its own band
(`InstanceDesc::band`, G136), and the fade reads that, so a scene or a patch with another band
(G246's) needs nothing here. An instance with no role carries no distance, and two kinds of patch
have none: the cards past the hand-off's own ring, placed alone, and a near form placed alone where
a scene is read whole. Those take the session's band (`renderer.flora.sward_near_m` and
`sward_fade_m`), which is what every instance's own word is made from today. Read as "no band, no
fade" instead, a card past that ring would darken where the same card inside it does not (the far
forms carry the cook's occlusion too), a step at the ring's edge.

**The hue is chlorophyll, and moves green alone.** The byte over 128 is the leaf's chlorophyll over
its material's. The reciprocal of a leaf's reflectance less its near-infrared one's is linear in its
chlorophyll over 525 to 555 nm, r² above 0.94 (Gitelson, Gritz and Merzlyak 2003, *J. Plant
Physiol.* 160:271–282, the abstract alone read, the text refused 2026-12-24: maple, chestnut, a wild vine and beech, **no grass**).
With the pixel's own green `g` and a grass leaf's near-infrared `n`, 0.35 (CLM 5.0's technical note,
table 2.3.1), the green at `c` times the material's chlorophyll is `g / (g/n + (1 − g/n) c)`. **It
starts from the pixel's green and not from a multiplier worked out for one leaf**, so a material of
another green, or a texture's texel, obeys the same law, and a green at or over the near-infrared's
is a surface chlorophyll does not explain and stays as it is. On the default blade (0.12) the
multiplier is `1 / (0.343 + 0.657 c)`: 1.154 at the cook's lowest byte (102), 0.886 at its highest
(153), 1.009 in the mean. The cook's range, ±20 % of chlorophyll from leaf to leaf, is
**uncalibrated**: the survey found (Zhang and others 2020, *Front. Plant Sci.* 11:1244, 421 species)
gives the spread between species, not between a sward's leaves.

**The age goes to a dead leaf.** CLM 5.0's table 2.3.1 gives grasses a visible reflectance of 0.11
for the leaf and 0.31 for the stem, from Asner and others 1998's grassland spectra; **reading that
stem as a senesced leaf is this page's**, not the note's. The ratio, 2.82, times the default live
blade's mean, in the colour of the sward's standing dead canopy ([the canopy's
colour](grass-sward.md)), is (0.249, 0.210, 0.132). **That is a colour the albedo goes to, linearly
in the age, not a multiplier of it**: a dead leaf has lost what made the live ones differ, and a
multiplier would send a light material past 1. Every kind's dead leaf is so the same colour, which
is **chosen**: no source read gives one by kind. The cook marks a blade aged with probability
`straw_share` (0.1 by default).

**What the sources let us take.** One table's numbers, one paper's law; no text, code or data:

| Source | Taken | Licence, read 2026-12-22 |
|---|---|---|
| CLM 5.0's technical note, table 2.3.1 | grass leaf 0.11 visible and 0.35 near-infrared, grass stem 0.31 visible | its source sits in the CTSM repository, whose licence (UCAR's) lets the software "and associated documentation files" be used, copied and changed with its notice kept |
| Gitelson, Gritz and Merzlyak 2003 | that the reciprocal reflectance is linear in chlorophyll, and over which bands | Elsevier's; no open licence found; the abstract alone read, the relation stated in our own words and none of its fitted constants used |
| Asner and others 1998 | nothing directly: the note's table derives its grasses from it | not read |

The model's current note gives the same grass leaf 0.05 and 0.28, from Majasalmi and Bright 2019,
and keeps the stem's 0.31. Taken instead, the near-infrared would move the default blade's green by
1.131 and 0.900 at the cook's two ends, and the ratio of dead to live would be 6.2, a dead leaf of
0.43: brighter than the stem it is read from, so the pair of one table is kept.

**What it moves at the hand-off.** The cards carry a neutral hue and no age, so the near blades'
mean tone leaves theirs behind by the straw: computed from the two albedos and the straw share, the
near mean's L\* rises by about 0.6 at a share of 0.03, 1.95 at 0.1 and 4.65 at 0.25, over a live
37.8. A kind with much straw needs its cards at the kind's mean tone (G305's ground, or a cook's).

**Where it is read.** Once, in the resolve, from the pixel's triangle's three vertices, so the
hardware, software and vertex rasterizers, the ray path and the drawn-only draw over it (R226) read
the same words. An aged blade still transmits what a live one does (0.8 of its reflectance, G237)
where CLM 5's stem has 0.12 against 0.31, 0.39.

**Where it is not read, accepted for this stage**: four other shaders light a blade and none asks
for its record, so each draws the kind's flat tone and no occlusion.

| Reader | When it meets a blade |
|---|---|
| a reflection's hit (`hit_shade.slang`) | its rays are the casters', which meet an untraced sward only inside `renderer.sward.caster_m` (0, off) |
| the bounce's gather (`gi_update.slang`) | the same rays |
| the water's traced refraction (`water_refract.slang`) | the same rays |
| the reference path tracer | its camera's rays meet every blade, so **a path-traced reference differs from the resolve on shaded pixels while the switch is on** |

The existing cases that hold two of these readers together, with the switch on, by what their scenes
contain (read, not run):

| Case | Why it holds |
|---|---|
| `reference_tests.cpp`, "at one bounce it converges to the resolve's picture" | no mesh with section 41 |
| `gi_cache_tests.cpp`, the bounce against the path tracer | the same |
| `surface_reflect_tests.cpp`, "the mirror pixels agree with the reference path tracer" | the same |
| `alpha_mask_tests.cpp`, "the reference path tracer sees through the holes" | the same; its sward is a hand-made quad with no record |
| `untraced_tests.cpp`, "the reference path tracer sees an untraced instance and is not shadowed by it" | its cube carries records only where a case sets them, and this one sets none |

None of them would differ, and none would notice: a case that holds the path tracer to a shaded
blade comes with the reader that shades one. `sward_steps_tests.cpp` cooks a real sward and prints
its table by the resolve alone; with the switch on the numbers move and its checks, which are
counts, do not.

**What it costs, by arithmetic.** Off: no stream, no constant set, and the read is folded out of
every pipeline; the resolve's block is 16 bytes longer. On: 4 bytes a vertex up to the last mesh
that has records, three 4-byte loads a pixel and, on a pixel whose three are not neutral, two
divisions. Its milliseconds are a flight's to measure.

## Not read

| Source | What it would have given |
|---|---|
| Svobodová and others 2013, full text (the PDF would not parse) | red fescue tillers by subspecies and year, the tiller weights |
| Pavlů and others 2006, *Grass Forage Sci.* 61:42–51 (the PDF would not parse) | tillers a m² in an *Agrostis capillaris* and red fescue grassland under intensive and extensive grazing |
| Brougham 1958, *Aust. J. Agric. Res.* (refused) | the leaf area index for 95 % interception, 7.1 for ryegrass (an excerpt, not used) |
| Kiniry and others 2011 (the PDF would not parse); wheat's 0.46 ± 0.007 (an excerpt) | grass canopies' extinction coefficients |
| Grant and others 1996, *J. Appl. Ecol.* 33 (the BES pages refused) | *Nardus* tiller numbers and its 2.5 leaves a tiller a season (an excerpt, not used) |
| an Australian perennial-grass fact sheet (MLA; would not parse) | live leaves a tiller: ryegrass 3, tall fescue 4, cocksfoot 4–5 (an excerpt, not used) |
| Hulme and others 1999; the Moor House report in full; Kopec and others 1987; Lee and others 2011 | cover, litter, moss and bare shares of grazed *Agrostis*–*Festuca* swards; a mown lawn's measured leaf area index |
| Wohllaib, "Procedural grass in Ghost of Tsushima", GDC 2021, slides (over the fetch's size limit) | blades a tile, tile size, LOD distances, the shading model, shadow cost, milliseconds |
| Jahrmann and Wimmer 2017, I3D, full text (over the limit) | culling constants, counts, timings |
| Boulanger, Pattanaik and Bouatouch 2009, IEEE CG&A 29(1):32–41, and Boulanger's 2008 thesis (refused) | the transition distances and blend between geometry, slices and texture |
| Sanders, GDC 2018 (only a garbled transcript); Horizon Forbidden West's vegetation | Horizon's grass shading and LOD, read |
| Bremer and others 2011 (two papers), Lee and others 2011, *Crop Science* | turf reflectance by band, NDVI by mowing height and drought |
| Deckmyn, Nijs and Ceulemans 2000, *J. Exp. Bot.* 51:1467–1470 (the catalogue page asked for a check a fetch cannot pass) | the fit of a canopy's mean blade angle to its height over its blade length, and its constants |
| a 1968 survey of seven temperate forage grasses' foliage angles (the BES record refused) | mean foliage angles by species (an excerpt says they differed little) |
| a leaf angle distribution study of natural plant populations, PMC4359433 (refused) | measured leaf inclinations, perhaps of grassland species |
| Sandmeier and others 1998, *RSE* 66, full text; Kimes 1983 | a lawn's hot spot and forward scatter, by band |
| Gitelson, Gritz and Merzlyak 2003 past its abstract (its publisher refused, 403, 2026-12-24); Asner and others 1998, *RSE* 63:243–257 (the PDF would not parse); the USGS spectral library's dry grass and lawn (refused, values and licence unread) | the reciprocal law's constants for a grass, and a senesced grass blade's reflectance by band (section 10) |
| maize and wheat leaf transmittance papers (Al-Abbas and others 1973 and Gausman and Allen 1973 scanned, Woolley 1971 refused, two NASA and Purdue reports' PDFs would not parse); Slapikas and others 2024 (reflectance only); LOPEX93, ANGERS (licences unread) | a grass leaf's visible transmittance by band, species and age (G237 took Majasalmi and Bright's means, section 7) |
| Moeller 2008; Razmjoo and others 1995; the 1978 *Agronomy Journal* study of 62 bluegrass cultivars | shoots a dm² and leaves a tiller of a lawn by mowing height |
| OMAFRA, USGA, GMA and Edinburgh standards (refused or unreadable) | read values of Ontario's mix and the sports heights given above as excerpts |
| Wheeler and others 2017 and its data | clover and weed cover in residential lawns |
| Toronto's parks turf standard | Toronto's own park heights and cycles (Brampton's and Guelph's stand in) |
| Inoue 1955; Finnigan 1979, 2000 (the second refused, 403, 2026-12-24); Py and others 2006 full text; Dupont and others 2010 | honami wavelength, frequency and speed in metres and hertz |
| Rodwell 1992's MG1, MG3–MG5 tables in full; Natural England TIN147 | heights, cut dates and standing dead of hay meadows and verges |
| *Glyceria*, *Carex acuta* and *nigra*, lyme grass, wood melick, *Luzula*, alpine fescues, *Festuca valesiaca*, *Stipa pennata* | their dimensions (no source reached) |
