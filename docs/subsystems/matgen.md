# matgen (domain)

**Purpose.** Tiled PBR sets by role, **generated**: a recipe of whole numbers builds the four
images a material pack's set holds — base colour, normal, roughness, height — for the roles the
engine's solvers ask a pack for and no pack has: a gravel bed, a sand bar, scree, rock faces,
ground floors, weathered wood, and the conifers' needle sprays (the one kind that is a card's
image and not a tile, with a fifth image: its outline). A photographed or diffusion-made pack is the owner's to make
([materials](materials.md), [content generation](../content-generation.md#material-packs)); a
deterministic, research-grounded one is the engine's, and with it a checkout that has fetched
nothing still draws gravel as gravel instead of a flat colour (roadmap G148; the sources and each
number against them: [generated material sets](../experiments/generated-material-sets.md)).

**Why this shape.** Three decisions:

- *A set is derived data, never a committed image.* A recipe (`engine.matgen.Set`) is integers
  only, so its canonical JSON is the same bytes everywhere and `set_key` (that text and
  `k_matgen_version`) addresses what it builds. `engine-content matgen` writes sets into a pack
  directory under the git-ignored `content/materials/`; the repository holds the generator and
  the recipes' defaults, as code.
- *It attaches where a pack does.* Every solver already resolves a part's set by role through
  `materials::resolve_set` over a `materials::Pack`. A generated set is a role in a pack whose
  directory the lookup reads **behind** the fetched one (`materials::pack_at`, below), so no
  solver, host or renderer file changed to use one, and a fetched role always wins.
- *The generator knows nothing of the image's edges.* Every clast, crystal, joint and leaf lives
  on the torus of the tile; see "A set tiles by construction".

It is a capability with no registrar: nothing links it but `engine-content` and its own tests, so
`ENGINE_WITH_MATGEN=OFF` removes the command and nothing else.

## How a set is built

`build_set(set, images, stats, error, window)` validates the recipe, fills a field of texels
(linear albedo, roughness, height in metres) by the recipe's kind, and finishes it the same way
for every kind:

- **Hollows.** The height is blurred (a wrapped box filter, twice, in integers) and a texel
  lying under the surface around it is darkened by `cavity_permille` times how far under it is
  (full at the kind's own depth: 0.6 of the median clast's thickness, a rock's relief, 4 mm of a
  floor). The resolve has no occlusion at this scale, and a bed whose gaps are as bright as its
  tops reads as a painted floor; a photographed set carries the same shade. *Traded:* it is shade
  baked into albedo, right for sky light and wrong under a low sun, and a knob so a renderer that
  gains micro-occlusion can turn it off.
- **Wetness.** `wet_permille` multiplies albedo by `1 - 0.5 wet` and moves roughness toward
  `0.2 + 0.25 roughness`.
- **The images.** Base colour through the texture build's own sRGB tables
  (`texture::linear_to_srgb8`); the normal from the height's wrapped central differences in
  metres per metre, OpenGL (+Y up the image: green points up, the one convention every frame the
  engine builds agrees with since R202, [tangent-space convention](../experiments/tangent-space-convention.md)),
  so its strength is the surface's real slope and
  `normal_scale` stays 1; roughness; height over the set's own range (`SetStats::height_min_m`,
  `height_max_m`).

### A set tiles by construction

A noise takes a lattice coordinate of any size and wraps its nodes by its own period; a clast,
a thallus or a leaf has its centre in integer sub-texels (a 256th of a texel) and every texel it
touches is wrapped; a joint trace is a level of a phase that winds the torus a whole number of
times; the hollows' blur wraps. No function knows where the image starts. `Window` moves that
start by whole texels, and **the test builds each kind from a window half a tile and three
texels over and requires every image to be the first build's bytes, rotated — zero bytes
different**. That is exact, not close, because every coordinate is reduced before it is used:
texels a side are a power of two, so a lattice coordinate is exact; a cell's point is taken
within its own cell; offsets from a centre are integer differences; the blur sums integers.
The seam is then a column like any other, and a second test says so directly (the step across
the edge lies inside the range of the steps within).

## Granular sets

A bed of clasts ([grounding](../experiments/generated-material-sets.md#a-bed-of-clasts)).

- *Sizes.* The recipe states what a pebble count would read — `d50_um`, `sorting_milliphi`,
  cut `truncate_milliphi` either side — which is the distribution **by area shown**. Clasts are
  drawn **by number** from the same normal in phi moved down by 2 s squared (s the sorting in
  ln D), until their plan areas sum to `cover_permille` of the tile; the cut is raised to three
  texels and lowered to a third of the tile where the image cannot hold the stated one.
- *Form.* The intermediate axis b is the drawn size; a = b over a draw from the `ba` range, c =
  b times a draw from the `cb` range; a clast lies on its a-b plane. The outline is the unit
  circle of the clast's frame cut by a polygon of five to eight edges standing at the circle for
  a well rounded clast and at the inscribed polygon for a very angular one; the top is an
  ellipsoid's cap, or a bevelled plateau broken by one ridge. Both go from block to pebble
  between roundness 0.15 and 0.65, not evenly over the scale: the roundness classes are
  logarithmic, and a "rounded" pebble has no faces left (an even mix left the default bed's
  pebbles faceted like cut stones, seen in its normal map).
- *Fabric.* The a-axis lies across the flow (the set's +u) for `alignment_permille` of the
  clasts; each top leans by the imbrication dip (half to one and a half times `imbrication_deg`)
  down the flow and by up to `scatter_deg` about any axis, capped at what the clast's thickness
  can show.
- *Placing.* Largest first, each at hashed positions on the torus, accepted where at most two of
  thirteen probes of its outline are already taken (clasts lean on each other); one that finds no
  place in 24 tries goes to a lower layer, seen down the gaps. The surface is the highest top at
  each texel.
- *Between the clasts.* A matrix of grains (`matrix_um`) of the same lithologies, a quarter of a
  clast's thickness down — or, with `openwork_permille`, voids: the matrix deeper and darker,
  and that share of the drawn clasts laid again, elsewhere, a layer down, because what shows
  down a gap in a talus is more blocks. `cover_permille` is the plan area drawn, as a share of
  the tile; what shows is less by the clasts' overlap (`SetStats::clast_cover`: 0.80 of the
  default bed for 1.0 drawn).
- *Colour.* Each clast is one lithology of the mix by share, its tone its own, with a grain
  inside it (`speckle`), a broad mottle, and for some a pale vein straight across. A clast past
  D50 strays from its lithology's tone less, by the square root of D50 over its size: the few
  largest clasts of a tile are its landmarks, and a pale or dark one among them is what the eye
  finds again every period ("Repetition").
- *Embedded* (`buried_permille`, G151). A filled bed's matrix stands higher by half that share of
  the median clast's thickness, and each clast settles into it by up to the share of its own;
  where the matrix's surface is above a clast's top the texel is matrix — the lower clasts lie
  half buried — and silt drapes a clast's foot where the matrix nearly reaches it (0.12 of a
  median thickness). The matrix's grains pale toward a silt by 0.6 of the share, and are drawn as
  cells with darker edges under a 2 cm mottle, so a matrix is grit and not a paste.
  `SetStats::buried_share` is the surface where the matrix stands over a clast (0.10 of the
  default bed; an unburied bed's smallest clasts also lie under the matrix's own level, 0.03).
  The default's 0.30 sits in the 25 to 50 % embeddedness class of Platts, Megahan and Minshall
  (1983); 0.35 left a third of the bed's surface as matrix in the first engine picture, a paste
  between the stones.
- *Film* (`film_permille`). A stable top carries a thin brown-olive film strongest on its crown
  and none down its sides; a fifth of the clasts carry none (turned or scoured), the rest
  0.4 to 1.15 of the strength.
- *Broken faces* (`broken_permille`). That share of the clasts has one more edge, a straight cut
  between 0.4 and 0.75 of the outline's radius, whose bevel stays sharp however rounded the rest
  is, and whose rock is 18 % paler: a fresh fracture.
- *Several depths* (`depth_layers`, openwork only). The drawn clasts are laid again once a layer
  down, for each of 1 to 3 layers, each layer a further 1.2 median thicknesses down and 0.72 as
  bright, so a gap shows blocks wedged at every depth and not one floor of them; the voids' floor
  lies under the deepest.
- *Roofed blocks.* An angular clast's top is cut by two fracture planes, not one, so it is a roof
  and not a plate.
- *Fines* (`fines_permille`, openwork only). An old talus fills from the surface down; that share
  (about: a one-octave noise cut at a level) of the voids is filled with fines a third of a median
  thickness down, which cover the lower layers there.

`SetStats` reports the count over every texel that shows a clast (`d16_mm`, `d50_mm`, `d84_mm`),
the share that is matrix, the clasts drawn and those in each layer, and the drawn clasts' mean
maximum projection sphericity.

## Rock sets

A rock face ([grounding](../experiments/generated-material-sets.md#a-rock-face)): crystals as a
cellular pattern at `grain_um`, each a mineral of the mix by modal share; relief of `relief_um`
half range from five octaves; up to two joint sets, the second across the first, each trace
shown along part of its length; a weathering rind over `rind_permille` of the face (the crystals'
contrast muted toward the rock's mean, tinted, stained) against fresh breaks a flake lower, the
patches cut from a low noise at the share's quantile so the share is exact; pits; bedding
laminae; and crustose lichen on the rind only. **Lichen by exposure is a parameter of the set, not
a mask**: one set is one exposure, and a mask by aspect over a mesh is the cover capability's.

What G152 added, each from the judgement of the first sets in the engine ("What the sets look
like"):

- *Form above the decimetre* (`form_um`): scallops a third of a metre across (dishes between
  sharp rims, a face that spalls in flakes, at 0.15 `form_um` at a cell's rim) and ribs half a
  metre apart running down the face (`form_um` peak to peak). **A broken step was drawn too and
  is gone** (`k_matgen_version` 3): 1.4 `form_um` on the 0.5 level of a two-period noise, whose
  contour is a set of curved closed loops. A rock set is sampled stochastically, which cuts that
  contour into offset pieces, and under a low sun each piece read as a lit and a shaded crescent:
  crescent stamps over the granite, the wet granite and the limestone, on a plane and on a block
  (`captures\sheet-near-after2.png` in the row's scratch). Softening the scallops (0.6 to 0.15)
  had not removed them; removing the step was the test of the diagnosis ("In the engine"). A
  step that would survive the sampling is a near-straight trace that winds the torus, as a joint
  does; not drawn.
- *Joints as worn gaps*: a floor of fines its own width (the width wandering along the trace from
  0.25 to 0.85 of `joint_width_um`), shoulders rounded as a quarter circle over two and a half
  widths, four widths deep; the hollows' shade does the rest.
- *Fresh breaks* keep 70 % of the crystals' contrast over the rind's and are stained a little
  too (newer, not new), behind a sharp edge (0.8 `relief_um` deep over a share step of 0.006).
- *Run-off streaks* (`streak_permille`): dark stripes down the face from every joint floor, near
  black, as the cyanobacterial and lichen films of the Alps' ink stripes
  ("Tintenstriche"). **Down the image is down the face** (+V up, the normal map's convention); a
  set laid with a rotation turns its streaks with it. For each texel, how far below the nearest
  source it lies, capped at 0.45 m, is an integer found by two sweeps down each column round the
  torus, so the streaks tile and do not depend on the window; they fade with that distance and
  are split into strands by a noise 3 cm across and 60 cm long. `SetStats::streak_share` is the
  face they darken by more than 15 %.
- *Lichen colonies* (`lichen_max_mm`): thalli from 2 mm across up to the recipe's largest
  (granite 120 mm), drawn log-uniformly with a skew to the small (an old face holds a few large
  colonies among many young ones), until their discs reach the Poisson cover; outlines lobed by a
  6 mm noise and broken by a 25 mm one; older and darker at the centre and eroded through in
  places on a colony past 40 mm, brighter at the margin; where two meet each keeps the texels
  nearer its own centre, so neighbours stop at each other. Five species: the map lichen with its
  black prothallus, the orange of *Xanthoria elegans*, grey, dark and white crusts.
- *Moss in a wet face's joints* (`moss_permille`): shoot tips over the joint floors and
  shoulders along that share of the joints' length, raised three joint widths.
  `SetStats::moss_cover`.

## Ground sets

A floor ([grounding](../experiments/generated-material-sets.md#a-floor)): the parts of the
sward's floor bake ([flora](flora.md#the-ground-under-the-sward-g141)) as sets — moss (shoot tips
in cushions) and soil (crumbs) split at the moss share's quantile, dead leaf fragments as a
Poisson cover of `thatch_permille`, live leaves with a midrib and tapered tips as one of
`live_permille`. `SetStats` reports the three covers.

### A floor at standing height (G187)

The parts above are all a few millimetres across, and G149's pictures showed what that gives at
1.7 m: flat felt colour. A standing eye reads a floor by what lies between 5 cm and 1 m
([grounding](../experiments/generated-material-sets.md#a-floor-at-standing-height-g187-2026-11-11)),
so the ground kind (`Ground` version 2) now builds that band, every part a field of the recipe
and zero in a recipe that does not ask for it:

- **A patch mosaic** (`patch_permille`): a field of 0.6 m and 0.2 m octaves that sets, where it
  is high, a turf's tall rejected tufts (longer, darker blue-green leaves, more of them dead)
  against its short-grazed lawns (shorter, yellow-green), a soil's and a moss's moist against dry,
  and where fresh straw lies over decayed litter.
- **Tufts** (`tuft_mm`): live leaves fan out from a tiller's centre, 6 to 20 a tuft, each rising
  from its base (its far end paler, lit) and lifting the tuft's top; `dead_permille` of them are
  straw. Without tufts a leaf lies anywhere, as before.
- **Clods** (`clod_mm`) of soil: cells of a cellular field whose lookup is warped by half a cell
  (a polygon's straight edges read as crazy paving), domed by `relief_um`, cracked along some of
  their edge, not all of it.
- **Cushions** (`cushion_mm`) of moss (versions 7 and 8): one a cell, its centre jittered and its
  radius 0.85 to 1.4 cells so neighbours overlap widely and the hollows are scattered pockets
  (version 7's radii under a cell left a hollow round every cushion: a net at 15 m), each a smooth bump `(1 - (d / r)^2)^2` joined to
  its neighbours softly (one less the product of one less each bump), so two cushions merge where
  they meet. A cushion's hue and vigour are blended across the bumps by their weights, so its
  tone falls off into its neighbours' rather than stepping at an edge; its crown is lighter and
  greener (lit yellow-green, the shaded body and a dry brown mixed by the crown, the hue and the
  wet-dry mosaic), its margins and the hollows between darker and wetter (0.8 of the crown's
  tone), each cushion's own vigour 0.7 to 1.3 of the tone, and its relief the crown over low hummocks of `relief_um`. Versions 5 and 6 drew a
  cushion as a Voronoi cell of one tone: creased domes (crazy paving) and then hard-edged tone
  patches (a camouflage print), both in the engine. A carpet with no cushions (the turf's
  underlay) keeps its flat tone, byte for byte.
- **Stones** part buried in the soil (`stones_permille`, `stone_min_mm` to `stone_max_mm`, radii
  log-uniform so small ones are many), ellipses whose crowns stand a quarter to three fifths of
  their minor axis above it, each filmed with the soil's colour (more at its foot).
- **Litter in two layers** (`decay_permille`): the decayed share first and dark, fresh straw
  over it on a mosaic of its own 0.22 m across, and lying with the lodged grass where
  `aligned_permille` asks, along a direction field 0.8 m across.
- **Mounds** (`mound_um` at `mound_spacing_mm`): a low undulation under everything, so the normal
  map shows at 15 m that the floor is not a plane. A thufur's 10 to 25 cm is the ground's
  geometry, not the texture's: the set carries a tenth of it.
- **The hollows' shade** reads over two centimetres and is full at a centimetre deep where a
  recipe has tufts or cushions (5 mm otherwise); it was 4 mm over 6 mm, a crumb's scale.

**A layer's share is the share drawn.** A clustered layer does not cover by the Poisson law (a
tuft's leaves overlap each other), so the litter and the leaves are laid until their cover
reaches the asked share; `SetStats::thatch_cover` and `live_cover` are the asked shares to within
a fragment's area.

The tile is 2 m at 2,048 texels (1 mm a texel) for all four, so the mosaic has a dozen patches a
tile. What says the floor is no longer flat are the measures under "What a standing eye reads".
Over seeds 61 to 63 at 256 texels (`msvc-debug`; the base is `k_matgen_version` 3 with its 0.5 m
tiles, this is version 5), with the bounds the test holds each role to — **chosen** between the
two, so the base fails every floor; the landmark ceiling the base meets except the moss:

| Role | contrast at 5 cm: base, now, floor | at 25 cm: base, now, floor | relief RMS mm: base, now, floor | landmark: base, now, ceiling |
|---|---|---|---|---|
| `ground/turf` | 0.018–0.021, 0.056–0.068, > 0.04 | 0.002–0.005, 0.035–0.051, > 0.02 | 2.6–2.8, 5.8–7.9, > 4 | 0.10–0.11, 0.14–0.15, < 0.30 |
| `ground/moss` | 0.035–0.058, 0.118–0.130, > 0.08 | 0.008–0.024, 0.086–0.102, > 0.04 | 0.44–0.65, 6.7–9.2, > 3 | 0.22–0.46, 0.28–0.33, < 0.45 |
| `ground/soil` | 0.053–0.065, 0.106–0.118, > 0.08 | 0.014–0.025, 0.037–0.059, > 0.03 | 0.57, 3.6–4.7, > 2 | 0.31–0.43, 0.22–0.26, < 0.40 |
| `ground/thatch` | 0.027–0.030, 0.045–0.046, > 0.035 | 0.006–0.012, 0.023–0.025, > 0.018 | 1.43, 4.2–5.6, > 2.5 | 0.14–0.17, 0.11–0.13, < 0.30 |

No source gives a photographed floor's block contrast at these scales; the floors say only that
the structure the base lacked is there. The thatch's is the weakest gain: a litter mat is one
material, and its decayed patches are held soft (fresh straw is laid over a decimetre-scale
mosaic of its own, at a rate that falls to 0.4 where the mosaic is high) because hard-edged ones
read as a cow's hide.

## Wood sets

`wood/plank` and `wood/log` (G188; [grounding](../experiments/generated-material-sets.md#weathered-wood-g188-2026-11-11)):
a softwood face, **its grain along the image's u**, as a sawn board shows it (`form: sawn`) or as
the outside of a log does (`form: log`), weathered toward grey.

- **The figure** is a phase across the tile — whole bands of `figure_um`, so it tiles — that
  wanders `wander_mm` across the grain over 0.7 m along it, and climbs `spiral_ddeg` (a log's
  spiral grain) as a whole number of bands over the tile's length. Each band is earlywood then
  `latewood_permille` of latewood, the share filtered over the texel's footprint in the phase so a
  band narrower than a texel keeps its tone instead of aliasing. Where the face runs along a ring
  the phase's gradient falls, the bands widen and fold into a flat-sawn board's arches.
- **Weathering**: earlywood toward a pale silver, latewood a darker grey, standing `relief_um`
  proud of the eroded earlywood; how far each place has greyed is `grey_permille` plus or minus
  `grey_patch_permille` over a 0.25 m field, so a board is grey to brown; `stain_permille` of dark
  streaks along the grain; fibres as fine streaks that follow the bands.
- **Knots** (`knots_per_m2`, `knot_min_mm` to `knot_max_mm`): the rings bend round each over three
  of its radii; its body dark, ringed and proud; a third are dead knots with a dark rim.
- **Checks** (`checks_per_m2`, `check_min_mm` to `check_max_mm`, `check_width_um`,
  `check_depth_um`): splits that follow one band (they open along the grain, wherever it wanders),
  widest at their middle, dark and deep.
- **Bark** (`bark_permille`, a log's): patches where a field long along the stem is lowest, exactly
  the share; plates `bark_plate_mm` long and fissured between, standing 6 mm proud so the
  hollows' shade darkens the wood at their edge.

**A consumer maps u along a member's length**, in metres: a 0.2 m board then shows a 0.2 m band
of a 2 m tile, and boards at different offsets do not repeat each other's band. A projection that
takes u from a world axis (the bridges' box mapping in `domain/bridges/src/mesh.cpp`, at this
row's base) runs the grain across a member that lies along the other axis; that is the
consumer's to turn.

## Spray sets

`conifer/needles`, `spruce/needles` and `pine/needles` (G203; the sources, the measurements and the
pictures: [conifer crown coverage](../experiments/conifer-crown-coverage.md#the-engines-own-sprays)):
**one branchlet an image**, for the conifers' whole-shoot cards
([flora](flora.md#the-conifer)), which take the image whole with the spray's axis along v from the
card's base. It is the one kind that is not a tile and the one with an outline: `SetImages::alpha`
holds each texel's share under the spray, the command writes it as the base colour's alpha, and a
card's material tests it at a half ([materials](materials.md), `UvLayout::card`). `tile_mm` is the
card's length, 450 mm.

**Why the engine has one.** A crown's cards are most of its silhouette, and a checkout with no
pack drew every card as a solid parallelogram. The forest's images were threads (17 to 26 %
opaque in strands three texels wide: the owner's "too thin"); the second leg's first sprays
filled the card to 53 to 57 % and measured dense, and in the engine every card read as a flat
dark plate. **A spray has structure, not mass** (the third leg, 2026-11-15; the sources are on
[conifer crown coverage](../experiments/conifer-crown-coverage.md#structure-not-mass-the-third-leg)):
a spruce's needles stand all round each twig, so a twig with its needles is a bottle brush three
to four centimetres across, the twigs leave their branchlet one after another and the card
between them is open; a pine carries tufts of paired needles at the ends of bare shoots. The
defaults are 25 % (spruce, conifer) and 33 % (pine) opaque, and what is asked of any image is the
structure: brushes several needles thick with gaps a brush wide between them.

- **The card under the image.** A conifer's card is not a square: it is as wide as the cards
  stand apart along their branch (`card_width_mm`, 200: the default conifer's needled reach of
  1.2 m over six cards), `tile_mm` long (450), and leans forward from the branch by
  `card_angle_deg` (55), a parallelogram. The spray is laid out in millimetres on that card and
  written through the card's map to texels, so a twig is as wide on the tree as its recipe says
  and a needle's angle to its twig is that angle in the world; the image itself looks stretched
  across and sheared. With no width the card is the square the tile is. *Traded:* a lateral's
  card is 0.8 as long and leans 50 degrees, a wider budget rung's card carries the image twice
  across ([flora](flora.md#the-conifer)), and each draws this one image: a twentieth off in
  length there, right in count.
- **The skeleton.** A twig from the middle of the top row down the image; side shoots at nodes
  `node_mm` apart, `per_node` a node, at `shoot_angle_deg` ± `shoot_spread_deg` to their parent,
  the longest `reach_permille` of the card's width across and shorter by `taper_permille` toward
  the twig's tip; their own side shoots the same way to `orders` deep, each as long as 0.45 of
  its parent allows. A shoot that would carry its brush out of the image is shortened to stay in
  it. *Spruce* (`form: spruce`): **several small boughs, not one comb**. The twig's side shoots
  stand 46 mm apart, to one side and then the other (not evenly: one in seven keeps its side),
  with open card between them, and each carries its own short twigs three times as close, so a
  side shoot with its twigs is a little frond a few centimetres wide. A first cut with side
  shoots every 20 to 30 mm and no twigs of their own read at 10 m as a fern's frond: a comb of
  thin parallel teeth. *Pine* (`form: pine`): whorls 95 mm apart, a node's three laterals evenly
  spaced round their parent from a drawn azimuth, each drawn as the eye sees it (the cosine of its
  azimuth across the view, the shorter for what points at the eye), needled on their last
  110 mm, so each is a tuft and the wood between the whorls is bare. The skeleton has a stream of
  its own, so a needle's numbers move no shoot.
- **The needles are drawn as a shoot is seen, not as a comb.** Each needle has an azimuth round
  its shoot (`flat_permille` of them lie in the spray's plane, as a shade shoot's do) and an angle
  to it (`needle_angle_deg` ± `needle_spread_deg`), and is drawn as that projection: one that
  points across the view shows its whole length (`needle_min_um` to `needle_max_um`), one that
  points at the eye a stub over the twig. The ones behind their shoot are drawn first, then the
  wood, then the ones in front; the last needles of a shoot close forward over its bud. **Its
  colour is a needle's own, and the light says how dark a crown is**: the recipe's colour is a
  needle's measured reflectance (G218, `k_matgen_version` 12; [light within a conifer
  crown](../experiments/conifer-crown-light.md#a-needles-colour)): the spruce's and the bare
  conifer's 0.078, 0.122, 0.039 linear, a one-year-old Norway spruce needle's 0.062, 0.139 and
  0.026 at 490, 560 and 665 nm (Hovi et al. 2022) as linear sRGB; the pine's 0.065, 0.115,
  0.070, a grey-green at the spruce's level (no pine needle was read). Until G218 it was a
  recalled 0.050, 0.100, 0.040, a fifth under the measured luminance. 0.8 of it behind a shoot to
  1.05 in front, each needle 1.2 times paler at its tip, the last fifth of a shoot (the year's
  growth) 1.17 times lighter, the current-year needle over the one-year-old, and ±
  `tone_permille` a needle. The second leg's sprays ran from half the colour to 1.1 of it by depth with a deeper
  hollow shade, to pass a ceiling on the mean, and a stand of them read near black. A pine's are
  pairs from one sheath, the second 5 to 11 degrees off the first, on the last `needled_mm` of
  each shoot, the wood behind bare. Inside a brush the needles touch (a spruce shoot shows 0.10
  to 0.21 of its needle area as silhouette, about half its envelope and more on a shade shoot)
  and its edge is ragged; between brushes the card is open. A fishbone of separate strands,
  which is what the first forest's image was, is neither, and its periodic gaps are what a mip
  chain cannot keep.
- **Nothing is narrower than four texels**, measured along whichever image axis shows the
  stroke's width best. A spruce needle is about a millimetre wide; the card's texels are 0.2 mm
  along the branch and 0.44 mm along the card, so a needle that runs along the card is drawn at
  its recipe's 1.2 mm and one that runs across it at 1.76 mm, which the encoder and the first
  mips leave standing ([texture](texture.md#alpha-tested-masks)); each tapers to half over its
  last three tenths and stands for the needles beside it that the image has no texels for:
  `needles_per_cm` is of needles **as drawn** (spruce 26, where a shoot carries 9 to 33; pine 14
  pairs). *Traded:* at arm's length the needles are stout; a recipe at 2,048 texels draws a
  spruce's at their true width and costs four times the bytes, for a view the card is rarely
  seen at (a 0.45 m card is 84 pixels long at 10 m on the 4K target).
- **The colour, the roughness and the normal agree with the outline, and the height is each
  needle's own round section and nothing else.** Under the outline's outside the colour is the
  needles' own (0.9 of their mean) and the roughness theirs, so no mip and no block of the encoder
  mixes a background into the spray's edge. The height under a needle is the crown of its section
  (0.3 of `relief_um` over its line, a twig's 0.2), whatever is drawn in front winning. **No brush
  has a round back and no needle is lifted over the ones behind it** (G203's fourth leg,
  2026-11-16, `k_matgen_version` 11). The third leg gave every brush a solid cylinder's height,
  its normal leaning 45 degrees at the edge, and stood each needle over its shoot by how far in
  front of it it was; measured in the engine under a sky, the same image with its normal map left
  out returned 15 to 26 % more light per unit of albedo at 10 to 100 m and 10 % more at 300 m,
  28 to 44 % more on the sunlit needles, and that was the sprays' darkening
  ([the measurement](../experiments/conifer-crown-coverage.md#where-the-light-went-the-fourth-leg)).
  Both were wrong for what a brush is: it is porous, its silhouette about half its envelope, so
  the sun reaches its far flank's needles through the gaps where a solid's far flank is unlit,
  and the crown's lean on flora's card normals already says which way a bough faces; and a
  needle over another is separated from it by air, where a height step makes a wall facing
  sideways along every needle's edge. The normal's step along the image's x is the card's own
  texel, not the tile's (`Field::texel_u_m`). The hollows' shade (above) darkens a texel between
  needles a little. The spray keeps a margin of 1.5 % of the image,
  so a card's sampler never wraps it across an edge. **A set has no translucency map** (a pack's
  role names five maps and none is one), and the resolve has no term that would read one: what
  light a bough takes on its far side is the renderer's, and is not built
  ([the grounding page](../experiments/conifer-crown-coverage.md#structure-not-mass-the-third-leg)
  says what the literature gives it).
- **On the torus all the same.** A spray never reaches the image's edge, and is still placed
  from window-free coordinates and wrapped, so the rotation test holds it as it holds a tile.
- **What an imported asset gets, and what a consumer regenerates.** An imported conifer or any
  other card gets nothing new: the renderer, flora and the texture build do not read a spray's
  kind. A pack's own needle roles win over these, so a scene whose pack names them draws what it
  drew; dropping them draws the engine's. After `k_matgen_version` 12 (G218's needle colour; 11
  was the sprays' height) a generated pack built before it is stale (`engine-content matgen --out <dir>` builds it again) and every generated
  mesh keyed against it, every conifer and every dead conifer recooks
  ([the fourth leg](../experiments/conifer-crown-coverage.md#where-the-light-went-the-fourth-leg)).

`SetStats`: `spray_cover` (the share of texels at a half or more: what a card keeps at level 0,
before the texture build), `spray_shoots`, `spray_needles`, `spray_needle_px`.

**Not the juvenile ribbons, and not fir, hemlock, cedar or juniper.** A juvenile conifer's
`<species>/juvenile_needle` is one needle a ribbon, which with no image is an opaque ribbon and
not sparse; the other evergreen profiles ask for `<species>/needles` and still draw opaque cards
with no pack (a flat fir spray and a scale-leaved cedar's are other pictures).

## The defaults

`default_sets()`, sorted by role; `engine-content matgen` builds them all.

| Role | Kind | Tile | What | Asked for by |
|---|---|---|---|---|
| `gravel/bed` | granular | 2 m | D50 45 mm, 1 phi, rounded, imbricated, wet through (a bed lies under its water), five lithologies, embedded 0.30, a film on its tops, 12 % broken | a channel's bed ([channels](channels.md)) |
| `sand/bar` | granular | 0.5 m | sand with a 12 % cover of granules and small pebbles, dry | a channel's bars |
| `rock/scree` | granular | 3 m | D50 110 mm, angular and roofed, openwork three layers deep, fines in 15 % of its voids, no fabric | named for scree and deposits; see "Not yet" |
| `rock/granite` | rock | 1.5 m | a monzogranite, 3.5 mm, 92 % rind (an old face), 16 % lichen up to 120 mm, form 22 mm, streaks | boulders, cliffs, deposits, a soil profile's stones ([rocks](rocks.md)) |
| `rock/granite_wet` | rock | 1.5 m | the same wet through, a darker rind, 4 % lichen, strong streaks, moss in 55 % of its joints | a recipe that names it |
| `rock/basalt` | rock | 1.5 m | a dark groundmass, vesicles, a rusty rind, form 15 mm | `RockType::Basalt` |
| `rock/limestone` | rock | 2 m | micrite, solution pits, a grey rind, 15 % lichen, form 25 mm, strong ink stripes | `RockType::Limestone`, the caves |
| `rock/sandstone` | rock | 1.5 m | buff grains, twelve laminae, one joint set, form 12 mm | `RockType::Sandstone` |
| `gravel/bed.1`, `.2`, `sand/bar.1`, `.2`, `rock/scree.1`, `.2` | granular | as their role | the same recipe from other seeds ("Repetition") | a consumer that picks a variant by place |
| `ground/soil` | ground | 2 m | loam in 35 mm clods, cracked, 8 % stones of 5 to 40 mm part buried, moist and dry patches, a little litter, mounds | the sward's cook (`--sward-assets`), a terrain layer |
| `ground/moss` | ground | 2 m | a moss carpet in 220 mm cushions that merge, lighter crowns and darker wet hollows, wet and dry patches, a little litter, mounds | the sward's cook, a terrain layer |
| `ground/thatch` | ground | 2 m | a litter mat: decayed below, fresh straw over it in patches, lying with the lodged grass | the sward's cook, a terrain layer |
| `ground/turf` | ground | 2 m | a grazed sward: live leaves in 110 mm tufts, short yellow-green lawns against tall dark rejected tufts, a fifth of the leaves dead, over litter, moss and soil | a terrain layer that names it, the meadow |
| `wood/plank` | wood | 2 m | sawn softwood boards weathered grey to brown: flat-sawn figure, latewood ridges, checks, knots, stains | a bridge's deck, rails and posts ([bridges](bridges.md)) |
| `wood/log` | wood | 2 m | the outside of a debarked log, silvered: spiral grain, long drying checks, knots, bark on 15 % | a bridge's logs, sills and stringers |
| `plaster/lime` | rock | 2 m | limewash over a lime render: one pale constituent worn here and there to the render, no joint, 6 mm of form, light streaks, nothing growing | a building's walls and ceilings ([structures](structures.md#materials-by-role)) |
| `stone/flag` | masonry | 4 m at 2,048 | laid flags: rows 35 to 60 cm wide of flags 45 to 90 cm long in a fine sandstone worn by feet, 8 mm joints of trodden earth 4 mm down, arrises worn | a building's ground floor |
| `stone/rubble` | masonry | 2 m | coursed rubble: courses 10 to 20 cm of rough stones 15 to 40 cm long, round-cornered, their joints wandering, 18 mm of lime mortar nearly flush | a building's plinth and chimney |
| `thatch/straw` | wood | 2 m | a straw coat: the figure's bands as stems 3.5 mm across, nearly straight, gold weathering to grey-brown, short dark checks between bundles, no knot | a building's roof |
| `plaster/lime_white`, `_cream`, `_ochre`, `_pink` | rock | 2 m | `plaster/lime`'s recipe with the wash's colour changed: this year's white, a little yellow ochre, a yellow ochre wash, red ochre | one village's houses ([structures](structures.md#variety-a-description-states)) |
| `thatch/straw_new`, `thatch/straw_old` | wood | 2 m | `thatch/straw`'s recipe a year old (gold, hardly stained) and long past silvering (charcoal, stained, its gaps opened) | the same |
| `spruce/needles` | spray | 0.45 m, one card | a Norway spruce branchlet drawn for a card 0.2 m wide leaning 55°: side shoots 46 mm apart with their own twigs, needles 10 to 17 mm all round, 25 % opaque | the spruce's whole-shoot cards ([flora](flora.md#the-conifer)) |
| `conifer/needles` | spray | 0.45 m, one card | the same recipe from its own seed (the bare `conifer` is the spruce's solver) | the bare conifer's cards |
| `pine/needles` | spray | 0.45 m, one card | Scots pine: whorls 95 mm apart, each lateral a tuft of pairs 40 to 60 mm long on its last 110 mm, bare wood between, 33 % opaque | the pine's cards |

### A building's surfaces

The last four rows are the structures' roles (G65, 2026-11-14). They began as recipes of kinds
that stood already, the least that gave a solved building a set for each surface; two still are,
and are stated as that, not as a model of the material:

- **`thatch/straw` is the kind `wood`**, because a coat of combed stems is, at a millimetre a
  texel, a grain: parallel bands of a few millimetres with dark gaps. u runs along the stems, so a
  roof's UVs run u up its slope. What it lacks is what makes a thatch a thatch close to: the
  stems' cut ends at the eave, the ridge's pattern, netting (the courses' steps are the
  structures' mesh now, [structures](structures.md#roofs)).
- **`plaster/lime` is the kind `rock`** with nothing growing on it and **no rock's stain**
  (`Rock::stain_permille` 0, since `k_matgen_version` 11). The kind tones a rind and even a fresh
  break by a broad stain field, patches about 15 cm across swinging the colour 0.92 to 1.08 and
  more under a rind; on a limewash those were the dark blots of the forest's need 143 (about 3 %
  on an inside wall, the same with the bounce's cache off). A wash renewed every few years carries
  no rind's iron stain; what wears on it is the render showing through and the rain's streaks,
  which the recipe keeps. Every rock keeps its stain at the default 1000, to the byte.
- **`stone/flag` and `stone/rubble` are the kind `masonry`** (below) since version 9. The first
  pictures of a house said why: a jointed rock face reads as cracked rock, not laid flags, and a
  bed of clasts in a matrix reads as cobbles, not a wall somebody coursed.

### Masonry

The kind `masonry` (`src/masonry.cpp`, `engine.matgen.Masonry`) draws **laid work**: units in
courses along the image's u, each course its own height from a range and each unit its own
length from a range, every course starting at its own place so perpends do not line up, with a
joint between units that has a width, a filling's colour and a depth. A unit is one of the
recipe's stones (its tone the unit's own), its top standing a little above or below its
neighbours' (`lip_um`), its arris falling away over `arris_um` and holding the joint's dirt, its
corners rounded in plan (`round_um`, so the joints widen where they cross), and its outline
wandering from straight by `wander_um`: little for a dressed flag, a good deal for a rubble
stone. Everything is on the torus: the courses' heights sum to the tile, each course's lengths
sum to it, the wander is a periodic noise, so the tile has no seam and a windowed build is the
same picture rotated. A wall's surface has u along it and v up and a floor's has x and z
([structures](structures.md#materials-by-role)), so courses lie level on a wall and run in rows
on a floor. The sets are **not** stochastic: three offset copies blended would cut every joint.

What it does not draw: a bond (headers, through-stones), quoins at a corner (a set knows no
corner), random rubble brought to courses every 30 to 35 cm, wear along a path, a slab's bedding
planes. The ranges and their sources (a conservation guide's snippet for flags, a builder's
textbook for rubble) are on [the structures' grounding page](../experiments/vernacular-shell.md#laid-work).

Rock sets are `stochastic` (R131: a rock set is laid over cliffs many times its repeat, as
`tools/pack-materials.ps1` defaults every `rock/*` role); the granular and ground sets are
tiled, `rock/scree` included, because three offsets of a bed of clasts blended is no bed.

## Repetition

A tiled set repeats at its period, and what shows the repeat is not the tile's texture but its
few most salient features: the brightest or largest cobble, a dark patch, a vein, seen again in
plain rows to the horizon (the first gravel bed in the engine, G149; the tiling literature frames
the goal as output with no visible repetition — Cohen et al. 2003's Wang tiles, Wei et al.
2009's survey — and sets no rule for how large a tile must be against its largest feature, so the
measure and its bounds here are this row's own). G153 acts where a recipe can:

- **The measure** (`SetStats::landmark_contrast`, `block_contrast`): the albedo's luminance over
  a 16 by 16 grid of blocks, and the largest and the RMS departure of a block from the tile's
  mean as a share of it. A block that stands out is a landmark seen again every tile. Measured on
  the base generator's 1,024-texel pack (the same measure over its base colour PNGs): the gravel
  bed 1.04 (one sixteenth of the tile twice the mean: one pale cobble filling it), the scree
  0.89, the sand bar 0.29, granite 0.37, turf 0.10. The test holds the tiled granular roles under
  bounds over three seeds ("Testing").
- **A larger tile where a role's features are large**: the gravel bed's tile is 2 m (its D84 is
  86 mm, its cut 180 mm: a one-metre tile held a dozen clasts past D84, each a landmark), the
  scree's 3 m; and the largest clast is a sixth of the tile at most.
- **The largest clasts' tone held** toward their lithology's (above, "Colour").
- **Variants**: `default_sets` writes `<role>.1` and `<role>.2` beside each tiled granular role,
  the same numbers from seeds mixed from the role's (`variant_of`, `k_tiled_variants`). **Who
  picks one is not this module's** (the resolve and the hosts' lookup are closed to it): a
  consumer would hash the lattice cell its surface's tile falls in (the terrain's tile corner, a
  channel's station) to pick one of the three, so neighbouring tiles differ and the same place
  always draws the same one; the seams between variants are then the seams between two beds,
  which a height blend or a placement's own edge has to carry. Asked of the hosts under "Not
  yet".

### What a standing eye reads

Three measures every build takes of its own result (`SetStats`, G187), for the band a standing
eye reads a surface by, between a few centimetres and a metre: `contrast_5cm` and
`contrast_25cm`, the RMS Weber contrast of the albedo's luminance averaged over blocks of the
power-of-two side nearest 5 cm and 25 cm (0 where the tile holds fewer than two such blocks a
side), and `relief_rms_mm`, the height's RMS about its mean. A surface whose structure is all a
few millimetres across averages out to one tone over 5 cm blocks and reads as flat colour at
1.7 m, whatever its texels hold; the landmark measure above is the other side of the same band,
a ceiling where these are floors.

## The command

`engine-content matgen [--out <pack dir>] [--texels <n>] [--role <role>]... [--set <recipe.json>]... [--force]`

builds every default (or the roles and recipe files named) into a pack directory: a role's
directory holds `base_color.png`, `normal.png`, `roughness.png`, `height.png`, a 4 by 4
`metallic.png` of zeros (a pack role names five maps) and `set.json`, which records the key the
images were built for, the recipe and what the build measured. A spray's `base_color.png` is RGBA,
its outline the alpha (where a card's cutout reads it); every other set's is RGB. **A set whose `set.json` records
the recipe's key and whose five files exist is not rebuilt**; the sidecar is written last, so a
run that died leaves no key. `pack.json` beside them is a pack's manifest, each role with its
key under `provenance` and each map with the SHA-256 of its file (G362), so the pack's hash — and
every generated mesh's build key — moves when a recipe, the generator or an image does. The hash is
over the bytes as written for a set the run builds, and over the file as it stands for a set it does
not build again and for a role the manifest already held that the run does not name; so a run reads
every image of the pack it does not write. **A role it does not name whose image is gone stops the
run** before anything is built (exit 1, the role named, the manifest as it was), because there is no
hash to record: name that role too and it is built, or, where its recipe is lost, take its entry out
of `pack.json`. What a changed image means for the keys, and what
becomes of a manifest from before the hashes, is
[what the key does not notice](materials.md#what-the-key-does-not-notice). One JSON line a set and
one for the pack.

### The default

`--out` defaults to `<repo>/content/materials/generated`. `materials::pack_at(dir)` reads
`dir/pack.json` and, behind it, `dir/generated/pack.json` (`materials::merge_packs`): a role the
fetched pack has is the fetched pack's, every other role the generated one's, and where there is
no fetched pack the generated one is the pack. Every host finds its default pack through
`pack_at(default_pack_dir(...))`, so after one `engine-content matgen` a worktree's rocks,
channels, soil and caves resolve their roles with no flag. The textures are built from the PNGs
by the texture step as any pack's are (`<ddc>/textures/<key>.tex`).

**What that leaves** (the hosts' files were not this row's): the sets are built by a command,
not on demand — a scene read does not call the generator when a role is missing; `tools/fetch-materials.ps1`
replaces the destination's contents, so fetching a pack removes `generated/` and the command is
run again (seconds, below); and a caller that names its own pack directory (every test) gets the
generated sets only by building them there.

## Same bytes everywhere

Every decision is a hash, an integer, IEEE `+ - * /`, `sqrt`, `floor` or the engine's own
`det::exp`, `det::log`, `det::sin`, `det::cos`; the sRGB encode is the texture build's committed
table. The build is single-threaded, so there is no thread count for the bytes to depend on.
`matgen_tests.cpp` pins the four images' hash for six defaults at 256 texels, taken on MSVC in
`msvc-debug` and re-taken for `k_matgen_version` 2 (G149 to G153; the turf's pin did not move,
since the ground kind did not change). **The Linux containers reproduce the version-2 pins**:
`linux-clang-debug` (2026-11-11 10:18, at 87eed81b) and `linux-gcc-release` (10:40, at
7ac75070) and `linux-gcc-release-v2` (13:13, at e4e3bfc6), `-Filter "matgen|materials"`, every
test passed. Version 3 (the step removed; the granite and sandstone pins re-taken):
`linux-clang-debug` (14:25, at 39896b51) and `linux-gcc-release` (14:35) passed;
`linux-gcc-release-v2` did not run for version 3 (the container lock was not had before the
row's hand-back). Version 4 (G188) added the two wood pins and moved no other; version 5
(G187) moved the turf's and added the moss's, the soil's and the thatch's. What the containers
made of versions 4 and 5 is under "What it measured". Version 9 (the masonry kind, 2026-11-15)
added the flag's and the rubble's pins, taken on MSVC in `msvc-debug`, and moved no other; its
container run is in the structures' row of the night's hand-back, not here yet. Version 12
(G218, the needles' measured colour) moved the three spray pins and no other, re-taken on MSVC in
`msvc-debug`; `linux-clang-debug` (2026-11-17 23:18, `-Filter "matgen|engine_content"`) printed
the same three hashes. The streaks' distance below a
source is an integer from two sweeps round each column, the lichen's owner of a texel is decided
by an f64 comparison of two quotients of the same arithmetic, so neither adds an operation a
toolchain rounds its own way. Nothing was needed that `core/math/deterministic.h` lacks: a normal draw is Box and Muller's
from `det::log` and `det::cos`, a cube root is `det::exp(det::log(x) / 3)`, a tangent
`det::sin / det::cos`.

## Budgets

A set costs nothing in a frame and nothing per tile: it is built once per recipe, by a command,
and from then on it is a pack's images — three textures a role the renderer uploads (colour,
roughness and normal; height is carried), 1.4 MB each at 1,024 squared and 5.6 MB at 2,048 in
the `.tex` container (the figures [materials](materials.md#the-first-pack-2026-10-19) measured
for a pack's maps of those sizes), shared by every mesh that samples the role. Nothing scales
with the world's size. What a build costs is under "What it measured".

## What it measured

`engine-content matgen --force` in `msvc-release`, every default, 2026-11-10 23:27 to 23:31 on
the shared machine (RTX 5090 box, 36 threads): **not a quiet run** — about twelve agents were
building and testing, the processors read 65 % busy at the end and free memory fell under 2 GB
at the start, so each figure is an upper bound. One thread; `build` is `build_set`, `write` the
five PNGs.

| Set | 1,024: build ms | write ms | PNG bytes | 2,048: build ms | write ms | PNG bytes |
|---|---|---|---|---|---|---|
| `gravel/bed` | 873 | 426 | 4,975,020 | 5,117 | 1,470 | 16,698,883 |
| `sand/bar` | 1,276 | 833 | 4,255,260 | 2,691 | 1,246 | 13,420,868 |
| `rock/scree` | 1,552 | 813 | 4,880,654 | 3,664 | 1,344 | 17,910,380 |
| `rock/granite` | 1,818 | 778 | 3,044,649 | 7,181 | 1,099 | 9,220,140 |
| `rock/granite_wet` | 2,294 | 614 | 2,812,091 | 7,174 | 1,155 | 8,468,409 |
| `rock/basalt` | 1,696 | 338 | 3,008,115 | 8,826 | 1,222 | 10,145,953 |
| `rock/limestone` | 2,598 | 572 | 3,459,416 | 9,344 | 1,492 | 11,728,415 |
| `rock/sandstone` | 2,554 | 746 | 2,911,626 | 6,866 | 1,167 | 9,887,204 |
| `ground/moss` | 1,013 | 357 | 4,796,841 | 5,815 | 1,733 | 15,933,246 |
| `ground/soil` | 983 | 315 | 5,227,616 | 5,973 | 6,132 | 20,619,558 |
| `ground/thatch` | 1,494 | 332 | 5,621,561 | 6,044 | 1,467 | 20,830,493 |
| `ground/turf` | 1,424 | 386 | 6,300,743 | 6,167 | 1,461 | 22,902,104 |

The whole command: **28.8 s and 51.3 MB of PNG at 1,024, 98.1 s and 177.8 MB at 2,048**, twelve
sets, 73 files; run again with nothing changed, 3.3 s and 1.8 s (it read twelve sidecars; since G362
such a run also reads and hashes every image, a cost not measured yet). An
earlier run of the same binary at 1,024 beside heavier load took 67 s, which is how far these
move with the machine. The rock kind is the dearest a texel (1.7 to 2.2 microseconds at 2,048):
some eighty lattice hashes in f64 for its crystals, relief, stain, joints and patches; nobody
has tried to make it cheaper, because it is paid once. Laying a floor's leaves walked each
leaf's whole bounding square at first (17.9 s for the thatch at 2,048); walking only the texels
near the leaf's line made it 6.0 s and the same bytes.

**Version 2** (G149 to G153), `engine-content matgen --force` in `msvc-release` at 1,024, every
default and the six variants, 2026-11-11 09:38 on the same shared machine, **not a quiet run**:
the processors read 77 % busy before and 65 % after, 21 GB free. Build ms a set: gravel bed 927
(G148: 873), sand bar 802 (1,276), scree 1,109 (1,552), granite 1,884 (1,818), granite wet 1,864
(2,294), basalt 2,103 (1,696), limestone 2,204 (2,598), sandstone 1,687 (2,554), moss 771, soil
785, thatch 1,108, turf 1,148; each variant within 15 % of its role. No set takes more than 1.25
times what it took (basalt, beside a different load), so none more than twice. The whole command
with eighteen sets: 31 s.

**Versions 4 and 5** (G188, G187), `engine-content matgen --force` in `msvc-release`, every
default, 2026-11-11 20:46 to 20:48 on the shared machine, **not a quiet run**: the processors
read 76 % busy before and 71 % after, 1.3 GB of memory free at the start (seven rows and the
main coordinator's five building beside it), so each figure is an upper bound. The whole command,
twenty sets: 81 s. The six sets at 2,048 texels, build and write ms, PNG bytes:

| Set | build ms | write ms | PNG bytes |
|---|---|---|---|
| `ground/moss` | 7,449 | 6,096 | 19,968,317 |
| `ground/soil` | 6,812 | 1,346 | 21,388,489 |
| `ground/thatch` | 8,279 | 1,457 | 24,082,966 |
| `ground/turf` | 9,275 | 1,311 | 27,488,617 |
| `wood/log` | 3,562 | 616 | 6,477,648 |
| `wood/plank` | 2,899 | 990 | 8,878,660 |

The ground sets at 2,048 cost about what G148's took at 2,048 (5.8 to 6.2 s beside lighter
load), from four times the texels of their old 1,024 default; the turf's leaves are the dearest
part (tens of thousands of fragments laid until their cover is reached). A ground or wood role
now uploads three textures of 2,048 squared — 5.6 MB each in the `.tex` container by
[materials](materials.md#the-first-pack-2026-10-19)' figures, 16.8 MB a role where its 1,024
form cost 4.2 MB; six roles, 101 MB if every one is resident. Nothing scales with the world.

Resident while a set is built: 72 bytes a texel at most (the field's 20, the hollows' three
integer planes, the granular kind's top, id, taken, rise and break planes — 14 — or the rock
kind's patch, owner, reach, source and streak planes — 17 —, or the ground kind's patch, mound,
underlay and two cover planes — 20 —, or the wood kind's phase, gradient and bark planes — 16 —,
the four images' 8) — about 75 MB at 1,024 squared, 302 MB at 2,048 (G148's: 61 bytes) — all
freed when the images are written.

**Owned data.** The recipe type (`schemas/matgen.schema`), the default recipes, `k_matgen_version`.
The pack directory `engine-content matgen` writes is derived data.

**Invariants.**

- A set built from any window is the first window's bytes rotated, a spray and its outline too.
- A default spray is 45 to 62 % opaque at its own size, no strand of it under four texels wide,
  its edge texels clear, and its colour outside the outline within a fifth of the colour inside.
- The grid count over a bed reads the recipe's D50 and sorting; a rock's fresh share and a
  floor's covers are the recipe's (a floor's litter and leaves to within a fragment's area).
- A ground set's contrast at 5 cm and 25 cm and its relief stand over the floors "A floor at
  standing height" names; a wood set's grain runs along u.
- No sixteenth of a tiled granular set stands out from its mean past the bounds "Repetition"
  names.
- Streaks and moss exist only where a recipe asks for them.
- A recipe out of range is refused with the field named, and builds nothing.
- The key moves with any field of the recipe and with `k_matgen_version`.
- The same recipe builds the same bytes on every toolchain.

**Public API.** `include/domain/matgen/matgen.h`: `Set` and its parts (from the schema),
`Window`, `SetImages`, `SetStats`, `read_set`, `validate_set`, `canonical_json`, `set_key`,
`build_set`, `default_sets`, `default_set`, `variant_of`, `k_matgen_version`, `k_tiled_variants`.

**Depends on.** `base`, `containers`, `math`, `hash`, `json`, `schema`, `log`, `texture` (the sRGB
tables; the mip chain in the tests), `matgen_schemas`. No capability.

**Testing.** `tools/dev.ps1 test -Filter matgen`: the rotation test over ten defaults (the wet
granite's streaks and moss among them, and the two wood sets); the seam's step; the grid count over five seeds (the
cover of what is drawn held on the same bed unburied); scree against the bed; a rock's shares
and a floor's covers over three seeds each; every default's mean albedo and roughness inside its
material's range; the landmark measure under its bounds over three seeds for each tiled role,
and the variants the same recipe from other seeds (G153); a rock face's form, streaks and moss
where asked and absent where not (G152); a bed part buried and a talus layers deep (G151); a wood
set's grain along u (the colour's step along a row under 0.7 of its step down a column), its
latewood share, checks, knots and bark where asked and none where not, over three seeds (G188,
5.5 s); each ground role's standing-height measures over their floors and its landmark under its
ceiling, over three seeds (G187, 7.7 s: twelve floors at 256 texels on 2 m tiles); each needle
spray's opaque share, strand width, margin, flat corners and colour either side of the outline,
at 1,024 texels over two seeds (G203); a mip
chain's mean; a recipe read, refused and keyed; the pins, nine roles (about 48 s in `msvc-debug`
on a loaded machine, 2026-11-11 20:34; the longest case the grid count's 8.3 s: it builds each
seed's bed twice, buried and not). `materials`' tests hold
`merge_packs` and `pack_at`'s generated pack; `apps/engine_content/tests/matgen_tests.cpp` runs
the command (two roles built, read back through `pack_at`, built again and skipped, a third role
joining the manifest, the refusals; 1.1 s), and its second case the images' hashes (G362: two
builds one manifest, each hash its file's, a painted image another key after a run and not before, in
a set the run names and in one it does not, a manifest without hashes written anew, a missing image
refused). Benchmarks: `tools/dev.ps1 bench -Filter 'matgen.*'`.

**Performance notes.** Nothing here is in a frame: a set is built once per recipe by the
command. Measured figures are in "What it measured" above.

## What the sets look like, and what a person would object to

### The ground and wood sets in the engine (G187, G188, 2026-11-11 evening)

Drawn as G149 drew its sets (`engine-view`, `msvc-release`, offscreen, 1,600 by 900, the earth sky
at 15:30 in July at 46.5 degrees north): each set a stripe of one flat ground, the camera at 1.7 m
looking two metres ahead and then fifteen metres along; "before" is the base's sets (built by the
base's own `engine-content`, version 3), "after" version 6, both drawn by this row's
`engine-view` (the renderer did not change). Two passes: version 5's pictures showed the moss's
cushion domes creased at every seam into crazy paving and the boards' weathering patches as a
checker at 15 m, which version 6 removed; its pictures are the ones judged. Beside the reels
r01, r04 and r19 (turf, a grazed alpine sward; r19's grey plank footbridges and silvered logs):

- **Turf** is no longer one flat green: at 1.7 m it shows tufts, dead leaves and a mottle of
  lighter and darker sward, and at 15 m a patchy lawn. Beside r01 and r04 it is still too even
  and too smooth: their turf's dark gaps between tufts and its bright blade tips come from
  geometry (the sward's blades), and a texture alone reads as a mown lawn, not a grazed alpine
  sward.
- **Moss**, as judged in version 6, read as a camouflage print: hard-edged cells of one tone
  each, worse beside the reels than the flat set before it. **Versions 7 and 8** (2026-11-12,
  after the review; two picture passes, the second judged, against reel r39's moss cushions on
  lava): version 7's cushions merged and their tone fell off softly, but a dark hollow ringed
  every one, a net at 15 m; version 8's overlap leaves the hollows as scattered pockets. It now
  reads as a soft, hummocky moss carpet at 1.7 m, with no edge anywhere. Still wrong beside r39:
  the cushions are all one size, so at 15 m the mottle is even; the colour is a dull olive where
  r39's lit crowns are a bright yellow-green; and at 1.7 m the surface is soft as velvet, without
  the shoots' fine texture a photograph shows.
- **Soil** reads as stony bare soil; its small stones are too uniformly pale specks.
- **Thatch** is the weakest: a straw-coloured litter with soft mottles, still close to one flat
  tone at 15 m.
- **Planks** read as weathered grey-brown boards with flat-sawn arches, knots and checks; on a
  ground plane at 15 m the 2 m tile's repeat is faint. Beside r19 the boards are a little too
  brown and too clean: its decks are grey with dark wet stains along their joints.
- **Logs**: the silvered wood and its long checks read; the bark patches read as cracked mud
  more than as bark, and at 15 m they repeat in a lattice on a plane (a log of 4 m shows two).

### In the engine (G149, 2026-11-11)

All twelve drawn by `engine-view` (`msvc-release`, offscreen, 1,600 by 900, the earth sky at
15:30 in July at 46.5 degrees north, no material pack but the generated one) as stripes of one
flat ground, each 16 m wide, from 1.7 m looking at the ground two metres ahead and fifteen metres
along it, and the four rock sets with a rock type on a block of that type from 2.5 m; before (the
G148 generator's pack) and after, from the same `engine-view` and derived-data root. Judged
beside the owner's reels r04 (lichen-splashed granite boulders, orange), r49 (a cobble bed and a
pale gravel bar), r19 (slabby boulders and scree), r03 and r23. Worst first, after the change:

1. **The four ground sets (`ground/turf`, `moss`, `soil`, `thatch`) read as flat colour** at
   1.7 m: felt green, felt brown. They hold their detail at the scale of a blade, which the
   sward's cook reads; as a terrain layer they are no floor. Not changed by this row.
2. **The rock sets on a plane read as a pattern at 15 m**: every set's tile carries the same
   density of joints, colonies and pale fresh breaks, and a flat plane shows it. Two pictures
   of the granite, the wet granite and the limestone were covered in crescent stamps
   (`sheet-near-after.png`, and `sheet-near-after2.png` after the scallops were softened); with
   the broken step removed (`k_matgen_version` 3, `sheet-near-after3.png` and
   `sheet-block-after3.png`) they are gone on the plane and on the block, and what reads in their
   place is speckled rock crossed by joint lines, pale fresh-break blotches and lichen spots.
   The blocks did not go flat: their form above the decimetre is the mesh's. Beside r04 the
   orange colonies are too few and too small, the rock too pale and too evenly speckled, the
   fresh breaks read as pale paint on the wet granite and the limestone, and the joints still
   read as cut lines more than gaps.
3. **`rock/basalt`** reads as dark slabs with polygonal joints, but its lichen reads as confetti:
   white and orange discs bright on near-black rock.
4. **`sand/bar`** reads as dry sand with a scatter of granules, flat: no ripples, no wet margin
   (one set is one state).
5. **`rock/scree`** — before, flat plates on a dark floor; after, a talus of angular blocks at
   three depths with small dark voids and a few pockets of fines. Beside r19 the blocks are all
   one pale tone (no weathered or lichened faces), their tops still mostly planes, and the fines
   pockets read as flat beige pools.
6. **`gravel/bed`** — before, polished pebbles in plain rows to the horizon; after, a bed whose
   rows are gone at fifteen metres, its stones packed and part buried in a grit, some broken,
   some filmed. Beside r49 the stones are too glossy (a wet bed's roughness under air) and the
   film too faint to read as the reel's olive-brown.

### Before the engine (G148, 2026-11-10)

Judged 2026-11-10 from the images themselves (base colour and normal at 1,024 squared), beside
the owner's reference reels r03 and the cobble riffle's motion sheet (a clear river over
cobbles, a pale gravel bar), r19 (a torrent among grey boulders under scree), r01 (meadow
floors) and r23 (dark wet rock under moss). **Not judged in the engine**: the night's GPU lock
was never had, so no set was seen on a mesh, under the sky, or at a distance; that is the first
thing to do with them. The nearest thing looked at was a CPU preview — the base colour lit
through the set's own normal map by one raking light, straight down, two tiles by two — in
which the gravel reads as a pebble bed with no seam, its largest cobbles plainly repeating
every metre, and the scree as crushed angular stone lying on a dark floor rather than a deep
talus: its gaps are too wide and too flat, and the lower layer of blocks is lost in them. The
bar is a photograph, and none of these is one:

- *`gravel/bed`* reads as a bed of rounded pebbles and small cobbles of several rocks, shingled
  down the flow, some crossed by a vein. Beside r03: every clast is a clean oval of one tone —
  no banding, pitting, weathering rings or broken faces; the reel's bed is olive-brown under
  algae and silt where this is neutral grey; nothing is larger than 18 cm or half buried; the
  sand between is uniform.
- *`rock/scree`* reads as angular blocks over dark gaps with more blocks below. Beside r19:
  each block is a convex polygon with one ridge, where talus is slabs and prisms with fracture
  faces; the gaps are flat dark pools; there are no fines in pockets and no lichen on old
  faces.
- *`rock/granite`* reads as a speckled granite at arm's length. The lichen thalli read as
  stamped patches of too even a colour, the fresh breaks as pale paint, the joints as pen
  lines; there is no run-off staining and no form above the decimetre.
- *`rock/granite_wet`* is the same face darker and smoother, evenly: no sheen that varies, no
  drips, none of r23's moss in the joints.
- *`ground/turf`* reads as mown turf from above. Beside r01 the leaves are straight needles of
  one width with no clumps, curl, seed heads or forbs.
- `sand/bar`, `rock/basalt`, `rock/limestone`, `rock/sandstone`, `ground/soil`, `ground/moss`
  and `ground/thatch` were built and measured and not looked at closely.

## Not yet

- **A spray is one layer of one branch end.** The cards of a crown all carry the same picture
  (flora turns and scales them); variants by seed exist only as recipes. Its needles are flat
  strokes with a normal map: seen edge-on a card is still a plane, which is why a conifer's lower
  branches read as plates up close (flora's geometry, not the image). No spray for fir, hemlock,
  cedar or juniper, and none for the juvenile ribbons.
- **Built on demand.** A scene read that finds a role missing could call `build_set` through a
  registration point and the derived-data cache, as a tile's mesh is built; it needs the hosts'
  lookup (`systems/renderer/src/scene.cpp`, `domain/content_build`), which this row did not edit.
- **`rock/scree` has one caller, the deposits' bed.** The bed samples the pack's `rock/scree`
  role first and its rock's role behind it (`k_scree_role`; [rocks](rocks.md#the-bed-is-rubble)),
  since a talus surface is fresh clasts and not the wall's face. Nothing else asks for it: a scree
  block's mesh and a cliff still take their rock face's set (`rock/granite`...).
- **Lithology from the formation.** The bed's mix and the scree's rock are the recipe's, not the
  scene's formation's; a recipe per catchment is the hook.
- **Height is carried and unread** by generated meshes ([materials](materials.md), "Not yet"); a
  bed of cobbles wants parallax or displacement at one metre.
- **Roughness is one channel in a BC7 slot**, as every pack's.
- **Fall sorting, ripples, a wet margin**: one set is one state; a bar's ripples and the sorting
  down a cone are the placement's or a later kind's.
- **The openwork lower layers** are the same blocks laid again, a layer at a time; a talus's
  blocks wedged at every depth would be a placement of their own.
- **Picking a variant by place.** The variants exist; no consumer picks one yet (the terrain's
  layers, a channel's bed and the hosts' lookup are other rows' files): a request under the
  row's hand-back. A placement of whole clasts in the resolve, or several sets by a mask, are the
  other cures, neither this module's.
- **Streaks run down the image.** A rock set laid on a mesh by triplanar or with a rotation has
  no idea which way is down; a streak points the way the image's -V points on that face.
- **The thatch's structure above the decimetre** (G187): lodged swathes, tussock bases; it still
  reads as one tone at 15 m.
- **A grazed sward's dark gaps and lit tips** are the sward's blades' to draw (flora's), not a
  texture's: the turf set is the floor under them and turf where none stand.
- **Wood the way a member is mapped** (G188): the sets run their grain along u; a consumer that
  maps u from a world axis runs it across a member that lies along the other one. A log's bark
  is a patch on a flat image; a log mesh with its own bark (and a bark set) would carry it
  better. The deck's wet stains along its joints and between boards belong to the consumer's
  mesh (per-board placement), not the set.
- **Ground and wood variants**: only the tiled granular roles have them (G153).
- The numbers marked not verified on the grounding page.
- **A leaf kind** for a species' leaf sets (G300) is designed, not built: [wetland leaf sets](../experiments/wetland-leaf-sets.md#the-kind-in-matgen).

## Capability contract (ADR-0027)

| Registration point | This capability | Status |
|---|---|---|
| Capabilities it requires | none | stands alone |
| Schema types | `domain/matgen/schemas/matgen.schema` | the recipe |
| Tick scheduler entry | none | nothing runs in a tick |
| Render-graph passes | none | a set reaches the renderer as a pack's images |
| Content-build derived step | `engine-content matgen`, keyed by `set_key` | a pack directory |
| Protocol methods | none | |
| Tunables | none | every parameter is the recipe's, and in the key |
| LOD policy | the texture build's mip chain; the far form is the set's mean | held by a test |
| Determinism | derived; the same bytes from every toolchain | pinned |
| Zero cost unused | no registrar, no static state | |
