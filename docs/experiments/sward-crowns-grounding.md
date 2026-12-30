# Crowns and tufts that stand on no lattice (G299)

Grounded and designed on 2026-12-14. Stage 1, the pattern in the solve, was written on 2026-12-16 and
corrects section 3.2's seams (two seams round a vertex could come nearer than the inhibition distance on
the tall tussock), section 3.6's residual and section 3.7's cases; it was built and its cases run on
2026-12-17 (3.7, nothing cooked into a scene or flown). Read again on 2026-12-16, the corner tiles as
built repeat about half the tall tussock's crowns exactly at the cell's vectors, and no form of this
stage's size keeps that under what an eye would find; section 3.9 works it, and stage 1 ends with that
finding. The row: the owner, walking the forest proof of concept, found the small tufts "very
regularly spaced, something to consider unlikely to happen in nature" (as the forest session reports
it), and the tussock forms' crowns line up in rows across cells.
This page reads what the sward does today from the code, grounds what a real stand of tussocks and
bunch grasses looks like in the statistics ecologists use, and then designs the engine's answer in its own
terms, with the cases that would hold it and the stages it would be built in. The questions that are the
owner's are at the end.

Pages beside it: [grass sward](grass-sward.md) (the forms, the cells that tile, the share),
[flora](../subsystems/flora.md#growth-forms-by-site-g137) (`tussock_spacing_m` and the placement).

## 1. What the sward does today, read from the code

**The crowns of a patch are a jittered lattice** (`domain/flora/src/sward.cpp`, the blade loop's tussock
branch). A tussock recipe (`tussock_spacing_m` > 0) lays `t_side = round(cell / spacing)` crowns a side on
a square lattice of pitch `s = cell / t_side`, each at `(k + 1/2) s − cell/2` and moved by a uniform draw of
at most `0.4 (s − 2 clump_radius_m)` along each axis. The two forms that use it:

| Recipe | Species | Spacing | Crowns a 1 m patch | Pitch `s` | Largest move a side | Move over pitch |
|---|---|---|---|---|---|---|
| `tall-tussock` | tufted hair-grass | 0.5 m | 2 × 2 | 0.5 m | 0.104 m | 0.208 |
| `short-tussock` | mat-grass | 0.25 m | 4 × 4 | 0.25 m | 0.060 m | 0.240 |

The turf between (`between_share`) is single leaves drawn uniformly over the cell and is not on the lattice.
A sod recipe lays its crowns on a lattice too (`side` columns, each crown drawn anywhere in its stratum and
pulled to its clump by `clumpiness`), which is a stratified sample, much finer (37 a side on the dense sod),
and not what the owner named; the cases of section 3 report it beside the tussocks.

**Every patch of the inner ring stands on the same lattice.** Since G257 and G272 every cell where the pool
poses the patch is settled (`sward_placement.cpp`, `settled`): its near form stands at the cell's centre on a
whole number of quarter turns. The lattice points `{±0.25}²` (tall) and `{±0.125, ±0.375}²` (short) are
carried onto themselves by a quarter turn, so over the whole inner ring the crowns of every cell fall on one
world lattice of pitch 0.5 m or 0.25 m, each moved by its small draw. That is the row and the column a
standing eye sees along an axis, and the grid seen from above. The pick among a family's variants (`random %
family.near.size()`, eight by `tools/sward-cook.ps1`'s default) and the turn change which jitter a cell
shows, never the lattice.

**How strong the lattice is, computed.** A lattice of pitch `s` whose points move by a uniform draw of half
width `j` keeps, at the lattice's own wavenumber `k = 2π/s`, the fraction `(sin kj / kj)²` of a perfect
lattice's peak in its structure factor, read here as the squared magnitude of the mean of `exp(i k·x)` over
the points (1 for a perfect lattice at its own wavenumber). For the
tall tussock `kj = 1.307`, **0.55**; for the short **0.44**. A field of independent random points has an
expected value of `1/N` at any wavenumber for `N` points, near zero for a field. So the move bought by the
40 % slack removes about half of the lattice's signal and leaves the other half: the stand reads as a
lattice with wobble, which is what was walked.

**The cards and the ground do not draw the same crowns.** Ring 1 places the card alone, at the cell's
centre where the class is certain but on a free turn (`out.kind == 1` always takes `free_turn`), and the
inner ring's card twin takes that free turn too while its near form takes the quarter turn (G257's stated
trade, so that card planes do not all face world X and Z). So through the hand-off band and at the inner
ring's edge a crown is drawn at one place by the blades and at another by the card. The ground under the
sward is one variant's top view repeated every metre (`tile_m` 1 in the layer), so past ring 1 the crowns
the image shows are one cell's, at a 1 m period.

## 2. The grounding

### 2.1 Telling regular, random and clumped stands apart

The statistics below are standard and are written here in this page's own words; the derivations are
mathematics and take no number from a source. For a stand of mapped crown centres at density `λ` (crowns
a square metre):

- **The pair correlation function `g(r)`**: the density of pairs at distance `r`, divided by what a random
  (Poisson) stand of the same density gives. `g = 1` is random at that distance, `g < 1` is regular
  (inhibition: fewer neighbours there than chance), `g > 1` clumped. `g = 0` below a distance is a hard
  core. A lattice shows peaks at its pitch, `√2` times it, twice it, and so on; a stand with no lattice has
  none past its first neighbours. A tiling that repeats crowns exactly has them at the tile's own vectors
  (section 3.9).
- **Ripley's `K(r)` and Besag's `L(r) = √(K/π)`**: the cumulative form (expected neighbours within `r`,
  over `λ`). `L(r) − r` below zero is regular up to `r`, above zero clumped. Being cumulative, it carries a
  small-scale effect to every larger `r`, which is why `g` is the sharper reading of the scale at which a
  pattern changes.
- **The Clark–Evans index `R`**: the mean distance to the nearest neighbour over `0.5/√λ`, its expectation
  in a random stand. `R = 1` random, `R < 1` clumped, `R > 1` regular. A square lattice gives `R = 2.0` and
  a hexagonal one the largest possible, `2.149` (`d` over `0.5 √(√3 d²/2)`).
- **The structure factor at a wavenumber**, used in section 1: the one statistic here that names a
  lattice by its pitch and direction, so it is the one the cases use to show the rows are gone.

The originals (Clark and Evans 1954, *Ecology* 35:445–453; Ripley 1977, *J. R. Stat. Soc. B* 39:172–212;
Wiegand and Moloney 2004, *Oikos* 104:209–229) were **not read**; nothing is taken from them beyond the
definitions, which this page states and derives itself. A review that would have served as a read source
(an updated review of point-pattern analysis in plant ecology, *Ecological Processes*, 2021,
doi 10.1186/s13717-021-00314-4) could not be opened: the publisher's page redirected to a
sign-in.

### 2.2 What is known of tussock and bunch-grass stands

| Quantity | Source, and how far it was read | Value | Licence |
|---|---|---|---|
| Regular at a tussock's reach | Hovanes, Harms, Gagnon, Myers and Elderd 2018, "Overdispersed spatial patterning of dominant bunchgrasses in southeastern pine savannas", *Am. Nat.* 191(5):658–667; **read** 2026-12-24 in an author's copy on the university's faculty pages: methods, Table 1, results | Three bunch-grass species at six sites in Louisiana and Florida, every tussock over **5 cm** basal diameter mapped in three **3 × 3 m** plots a site, each tussock kept as its own outline. Tussocks were more evenly spaced than random **for every species and site at under 0.3 m**; the authors read it as a mechanism centred on each tussock and set by distance, such as competition between neighbours. Table 1, the dominant species alone: mean tussock diameter 0.12 to 0.19 m, the O-ring statistic regular out to **0.1 to 0.3 m**, which is 0.67 to 2.0 mean diameters, and **clumped in a narrow band past that in 3 of the 18 plots**, at 1.1, 0.6 and 0.8 m | Text © 2018 the University of Chicago, CC BY-NC 4.0; numbers cited from the text. The plots' maps are a dataset under CC0 1.0 (Zenodo record 4958978), **not opened**: no number here comes from it |
| Regular near, clumped farther, and not consistently | Dickinson and Norton 2011, "Divergent small-scale spatial patterns in New Zealand's short tussock grasslands", *N. Z. J. Ecol.* 35(1):76–82; **read** 2026-12-24, the journal's own PDF | *Festuca* tussocks mapped in **15 plots of 56 to 400 m²** at four sites, analysed to **300 cm**. Ripley's `K` read regular at about **20 cm** and clumped **past 40 cm**; the inhomogeneous `K` and the inhomogeneous pair correlation gave no consistent pattern within or between sites. The inhomogeneous `K` was clumped in 3 of the 15 plots and regular under 40 cm in 10; the pair correlation was regular under 20 cm in 9 and **clumped at some scale in 8**, all four Mt John plots among them | © New Zealand Ecological Society; numbers cited from the text |
| A tussock graminoid's density and spacing | USDA Forest Service, Fire Effects Information System, *Eriophorum vaginatum* species review; **read in part** (the first 100,000 of 258,000 characters: "Stand structure" and "Vegetative regeneration"); FEIS cites its originals by number and none of them was read | **1.25 to 11.25 tussocks/m²** over 34 plots in central and northern Alaska; usually **2 to 4/m²** on the Seward Peninsula; **5 to 8/m²** in the western Canadian low Arctic; over 3/m² in a Québec peat field. Tussocks usually **under 50 cm** apart near Fairbanks, and roughly evenly spaced at a few inches to **61 cm** at Imuruk Lake; tussocks "closely spaced at approximately regular intervals". Older tussocks 5 to 80 cm tall, with under 100 to over 600 tillers; daughter tillers form beside their parents and push them to the tussock's edge | A U.S. federal agency's publication; numbers cited from its text |
| Tufted hair-grass's own stand | Same system, *Deschampsia cespitosa* species review (Walsh 1995); **read whole** | Densely caespitose; on a wet meadow its root crowns form hummocks with low troughs between; on favourable moist sites in nearly pure stands. No tussock density, diameter or spacing | As above |
| The meadow's height mosaic | Olofsson, de Mazancourt and Crawley 2008, already grounded on [grass sward](grass-sward.md#where-two-forms-meet-the-transition-band-g138-2026-11-09) (the abstract) | Vegetation height decorrelates over about **2.1 m** in grazed grassland | As recorded there |

**Not read**, and no number taken: van de Koppel and Crain 2006, "Scale-dependent inhibition drives
regular tussock spacing in a freshwater marsh", *Am. Nat.* 168:E136–E147 (the publisher refused the
fetch and its PDF could not be read as text; a search's summary said the sedge *Carex stricta*'s regular
spacing is best explained by inhibition strongest at some distance from the tussock, and gave a mean
spacing that is not used here because it was not read); Briske and Derner 1998 (the habits, already cited
on the grass sward page for the classification only); Aguiar and Sala 1994, *Oikos* 70:26–34 (Patagonian
tussocks ringing shrubs, the abstract not found); Davy 1980's *Biological Flora* of *D. cespitosa* (not retrievable when G137 sought it) and the *Biological Flora* of *Nardus stricta*
(not sought tonight), which would give the two recipes' own species; Purves and Law 2002 (*J. Ecol.* 90:121–129; not sought far enough to open); and the corner-tile literature
of computer graphics (Cohen, Shade, Hiller and Deussen 2003; Lagae and Dutré 2006) on which the
construction of section 3.2 is modelled in kind, but whose papers were not read: the construction below
is derived here and is the engine's.

### 2.3 What the sources settle, and what the design takes

- **A stand of tussocks is regular at the scale of a tussock's own reach.** Every source read agrees:
  under 0.3 m for bunch grasses over 5 cm wide (Hovanes), about 20 cm for short *Festuca* tussocks
  (Dickinson and Norton, by `K`), and approximately even intervals for cottongrass tussocks under 50 cm
  apart (FEIS). The design takes an **inhibition distance**: no two crowns' centres nearer than a
  multiple of the crown's own width. It takes **0.30 m for the tall tussock** (crowns 0.24 m wide, so
  1.25 times the width), which is Hovanes's scale; the short tussock's crowns are 0.10 m wide and take
  0.125 m by the same factor, a choice that no source read sets for mat-grass.
- **Past that reach a stand is random or clumped, and the clumping is not a fixed law.** Dickinson and
  Norton's clumping past 40 cm mostly went when the analysis allowed the density itself to vary over the
  plot: by `K`, 3 of 15 plots kept any, and the authors take the difference as a sign that the
  density itself changes from place to place. **It did not vanish**, as this page said from the abstract: by the pair correlation 8 of 15
  plots are clumped at some scale, and 3 of Hovanes's 18. The recipe's default is unchanged
  (`crown_clump_share` 0). The design means to draw
  the stand **random past the inhibition distance** (as built at stage 1 it is random within a cell and
  repeated exactly at the cell's vectors, section 3.9), and leaves the larger variation to what already varies the
  sward's density from place to place (the paint, G272's share, the stature mosaic at 20 m). A clump field
  of its own is offered beside it, off (question 1).
- **No lattice at all.** None of the sources describes a stand on rows; the regularity they find is a
  deficit of near neighbours, which is `g < 1` below a distance and no peak beyond it. This is the
  property the row wants. The corner tiles as built remove the old lattice's peaks and add twins at the
  cell's vectors (section 3.9); the cases count those twins rather than deny them.
- **Density.** The tall tussock's 0.5 m spacing is 4 crowns/m², inside the cottongrass range of 1.25 to
  11.25/m² (another tussock graminoid; no tufted hair-grass density was read). The short tussock's 16/m²
  of 10 cm crowns is outside every range read and stays the authored value it was. **The recipe's spacing
  becomes a mean density, `1/spacing²`**, which is what the row asks.

## 3. The design

### 3.1 Three ways, and the one taken

The row names the candidates: more patches a set with the pick, a turn and a shift; or crowns as instances
of their own over the cells; decided against the memory a patch's instancing saves.

1. **Crowns as instances of their own.** The crowns become a placement of their own, a few crown meshes of
   a few hundred triangles each, placed by a hard-core process over the whole field. Its pattern would be
   exact. Its cost is the instance count: four instances a square metre for the tall tussock and sixteen
   for the short, against one patch a square metre today, so a short-tussock meadow of 20,000 m² in the
   inner ring adds 300,000 instances, against 120,000 to 185,000 in the whole of the forest's v36 at
   1080p (grass sward page, G137's table). On the ray path every scene instance carries its own bottom-level structure in the
   per-frame set and a top-level record each frame ([renderer](../subsystems/renderer.md#the-ray-tracing-chains-memory)), and
   each is 96 bytes of `gfx::InstanceDesc`. And **ring 1 cannot follow**: its cards stand for a whole
   patch; a card a crown would multiply ring 1's instances, which already fill the pair budget in the
   owner's 4K run, by the crowns a square metre. So the far form would not draw the same stand. **Not
   taken.**
2. **More variants, each laid out as a pattern that wraps on itself, with the pick and the turn.** Each
   variant's crowns would be drawn by the inhibition rule on the cell as a torus, so one variant beside
   itself is seamless; but neighbouring cells draw independent variants, so along every cell edge the two
   sides do not know each other's crowns. Integrating a disc's cap across an edge, the expected number of
   neighbours across an edge nearer than the inhibition distance `d` is `λ · (8/3) d³` a crown for a 1 m
   cell: **0.29 for the tall tussock** (`λ` 4, `d` 0.30) and 0.08 for the short; nearer than a crown's
   width (crowns overlapping), 0.15 and 0.04. Three crowns in ten crowding a neighbour, all of them on the
   cell lines, draws the grid back as a line of doubled crowns every metre. **Not taken.**
3. **Corner tiles: patches whose crowns agree with every neighbour's.** Each vertex of the cell grid takes
   one of `C` colours from its own hash; a cell's patch is the tile cooked for its four corners' colours;
   the crowns near any cell edge are a function of that edge's two corners alone, so both cells draw the
   same crowns there, and the inhibition holds across every edge. The patch stays one instance a cell (the
   instancing is kept) and stands where today's settled patch stands. The pattern has no lattice; what
   repeats is a corner's pattern, at random vertices. **Taken**, with `C = 2`: sixteen tiles a class.

### 3.2 The crown pattern in the solve

`engine.flora.Sward` gains, all of them a tussock's only and all left out of the canonical text when at
their defaults (as `sliver` is), so that **a recipe naming none cooks the bytes it cooked under the key it
had, and `k_sward_version` does not move**:

| Field | Unit, range | Default | Meaning |
|---|---|---|---|
| `crown_pattern` | `"lattice"` or `"corners"` | `"lattice"` | today's layout, or the corner tiles |
| `crown_inhibition_m` | m, 0 or `2 clump_radius_m` to `tussock_spacing_m` | 0, read as `2.5 clump_radius_m` | no two crown centres nearer (section 2.3) |
| `crown_clump_share` | 0 to 0.9 | 0 | the share of crowns drawn near an earlier crown, past the inhibition, as offspring (question 1) |
| `crown_clump_m` | m, `crown_inhibition_m` to 1 | 0, read as `3 clump_radius_m` | how far from its parent an offspring stands |
| `crown_corners` | 0 to 15, `c00 + 2 c10 + 4 c01 + 8 c11` | 0 | which tile of the set this cook is, its four corners' colours; the cook tool writes it, an author does not (built as one index at stage 1) |

The recipe's `tussock_spacing_m` keeps its range and becomes the mean density `λ = 1/spacing²`. The recipe
refuses `λ π (d/2)² > 0.4` (a covered share safely under what sequential placement of discs can reach;
the tall tussock is 0.28, the short 0.20) and `d` over 0.32 of the cell (below).

**The construction**, a pure function `sward_crown_centres(params, corners)` in `sward.h` that the solve
calls and the cases call, all in `f64` from the solve's existing `Rng` streams (integer state, `unit()` an
exact conversion) with additions, multiplications and comparisons of squared distances only: no square
root, no transcendental, so the same bits on every toolchain under the tree's contraction rule.

1. **A corner's pattern, one a colour.** For each colour `c`, crowns are thrown over a square of one cell's
   side centred on the vertex (it spans the quarter of each of the four cells round it), from the stream
   `(seed, colour c)`, each kept when no kept crown is nearer than `d`, to the count `λ · (cell − d)²` rounded
   by the stream; nothing within `d/2` of the square's boundary. Every tile of the set holds the same
   pattern at a vertex of that colour, so the four cells round a vertex draw one pattern in four parts.
2. **An edge's seam, one an ordered pair of colours and an orientation.** The squares of an edge's two
   corners meet on the line through the edge's middle at right angles to it, and leave an empty band `d`
   wide along it. Within `d/2` of the edge on both sides, that band is filled from the stream `(seed, a,
   b, orientation)`, each crown kept against both corners' patterns and the seam's own crowns, and at
   least `d/2` off the two diagonals through each of the edge's vertices, to the region's area times the
   density. Both cells of the edge draw the same seam. Eight seams at `C = 2`.
3. **The tile's own cross.** What is left is the part of the two bands through the cell's middle that is
   `d/2` or more from every edge (the seams hold the rest): filled from the stream `(seed, the four
   colours)`, each crown kept against everything its four corners and four seams placed, on both sides
   of the cell's edges. A neighbour's cross is `d/2` or more from the shared edge on its side, so the two
   are `d` apart without knowing each other, and this step may differ from tile to tile freely.

**Corrected at stage 1 (2026-12-16), worked by hand before the code.** This section first took the seams
to `d` from the edge and the cross from `d`. The four seams round one vertex are placed by four
different pairs of corners and know nothing of each other, so they must lie `d` apart; with seams `d`
deep, the nearest points of two seams round the vertex at the cell's origin are `(h − d/2, d)` and
`(d, h − d/2)` for the half cell `h`, `√2 (h − 3d/2)` apart, which is under `d` for every `d` over
`h / (1.5 + 1/√2)` = 0.2265 of a 1 m cell: the tall tussock's 0.30 among them, so two crowns of
neighbouring seams could have stood 0.07 m apart. With seams `d/2` deep they are `√2 (h − d)` apart, under
`d` past 0.293 of the cell; the diagonals' margin (each seam's crowns `d/2` or more off the two
diagonals through each of its vertices, which separate the seams round the vertex) closes the rest for
every `d`. It leaves four slivers a seam with no crown, right triangles of legs
`t = d (1 + 1/√2) − h` where that is positive: 7.3 × 10⁻⁵ m² each on the tall tussock, none on the short.
The cross, `d/2` from the edges in place of `d`, is then larger (`2d (cell − d) − d²`, 0.33 m² on the tall
tussock against 0.15 m²). Every distance holds for any `d`; the density and the absence of gaps do not.
Past `√2 − 1` = 0.414 of the cell the slivers meet, the seam shrinks to the diamond
`|u| + |v| ≤ h − d/√2`, and the edges' middles hold no crown: at `d` = 0.45 in a 1 m cell about 27 % of
the cell is empty, a 1 m grid of holes, and at 0.5, 41 %. The recipe therefore refuses `d` over **0.32 of
the cell**, where the slivers take `4t²` = 0.0086 of it (corrected at stage 1, 2026-12-16; the first draft
allowed half the cell). The areas: the corners' `(cell − d)²` a cell, a seam's `d² − 2 t²` for the sliver's leg
`t`, the cross's `2d (cell − d) − d²`; on the tall tussock 1.96, 0.36 and 1.32 crowns, on the short
12.25, 0.25 and 3.25.

**Filling to the count.** The first draft refused a pattern whose throws ran out before its count.
At the tall tussock's cover a seam's square of `d` a side can be shut entirely by two corner crowns
standing at its two sides near its middle, and a cross of one or two crowns can be shut by its first
crown standing at its centre, so a refusal would make a cook depend on its seed's luck. Instead each
region tries eight fills from eight streams and keeps the first that holds its count; a seam's
shortfall is made up in the crosses of its two cells, each crown with an even chance in each, so the
field's mean holds; a cross's shortfall stands and is reported, and the density case holds the mean.
How often either happens is the first run's to read (the density case prints both).
4. **Clumps, if asked.** In each of the three steps, `crown_clump_share` of that step's count is drawn as
   offspring: a crown placed within `crown_clump_m` of an earlier one of the same step, inside that step's
   own region (a corner's margin stays empty), kept against the hard core `2 clump_radius_m` only, not
   against `d`. With the share at 0 the pattern is regular at `d`, random past it within a cell, and
   repeated exactly at the cell's vectors (section 3.9).

A crown holds `per_crown` blades as today (the count the recipe's `blades_m2` gives at the mean density),
and the turf between is as today. So **a tile's blade and triangle counts vary with its crown count**: the
mean over the set is the lattice's, and the triangle budget is checked against the set's largest tile, the
cook's report giving the set's range. This keeps a crown a crown, rather than thinning crowns in a crowded
tile.

### 3.3 The placement

A family cooked as corner tiles says so (`"corners": 2` in the entry's family, its `near` and `cards` lists
the sixteen tiles in the order `c00 + 2 c10 + 4 c01 + 8 c11`). For such a family, in `tile`:

- **The tile from the corners.** A vertex's colour is a bit of `hash_combine(hash_combine(world_seed, seed
  ^ k_corner_salt), vertex key)`, the key the vertex's world cell coordinates as two `i64`, so the four cells
  round a vertex, in any tile, ring or request order, read one colour. Four hashes a cell; a vertex's could
  be shared along a row, which is not worth the state beside the cell's other hashes.
- **No turn, no move.** The near form stands at the cell's centre unturned (still tipped to the ground by
  `patch_rotation`, capped as today), because a tile's corners are in the world's frame. The quarter turn's
  variety is the tiles' now.
- **The card stands with its near form.** The inner ring's card twin and ring 1's card take the near form's
  place and turn, in every ring, so a crown is drawn at one place by every form of the cell. G257's reason
  for the cards' free turn (planes facing world X and Z everywhere) is met in the cook instead (3.4).
- **A cell between classes.** In the inner ring G272's share thins the class above, as today. Ring 1's pick
  between classes is G275's ground; stage 3 makes a tussock form's lower classes a subset of the full
  class's crowns (each crown carries a rank from its stream, and a class at density `f` keeps the crowns of
  rank under `f`), so a cell picked to a lower class in ring 1 draws some of the inner ring's crowns and no
  other. A field painted at a class's own density draws one stand in both rings.

A family with no `corners` places exactly what it did (the forms tests' pins hold it).

### 3.4 The cards

A corner tile's cards turn **group by group in the cook**: the two upright planes of each of the sixteen
bake groups a square metre (`sward.cpp`, the card level's `plane` 0 and 1) take a yaw about the group's
centre from the tile's stream, and their bounds are taken along the turned axes. The card still pictures
the group's own blades, so the crowns stay where the blades put them, and the planes face every way across
a field although the patch is unturned. It costs nothing at run time and no triangle. A recipe with the
lattice keeps its cards' bytes.

### 3.5 The ground's image

The layer's top view is one tile repeated every metre. For a corner family it is baked from the tile whose
four corners share one colour, which (alone of the set) wraps on itself exactly, so the G257 wrap stays
exact. Its crowns still repeat at a 1 m period past ring 1. Question 3 offers a 4 m block (sixteen tiles
whose vertex colours wrap on a 4 × 4 torus), baked at the same texels a metre.

### 3.6 Costs

| | Today | Corner tiles |
|---|---|---|
| Meshes a tussock class | 8 near + 8 card (the cook's default) | 16 + 16 |
| Bytes a class, estimated from the ribbon tall sod's 18.9 MB for 16 + 16 (grass-kinds.md) | about 8 to 9 MB | about 16 to 19 MB |
| Instances, triangles and pairs a square metre | one patch | one patch, the same mean |
| Placement a cell | as G138's cost | four hashes more |
| Cook of a class | 8 patches and their bakes | 16, about twice the time (the ribbon cook took 301 s for 16) |
| Frame | | unchanged in expectation: the same triangles and instances |

**Where the research and the budgets were traded.** The research says every crown is placed by its
neighbours, over the whole field. The budget keeps the patch as the unit of instancing (one instance a cell,
its bytes shared by every cell drawing the tile), and pays for the agreement between neighbours with eight
more meshes a class and one residual: the field's mean density repeats each corner's pattern, so it keeps,
at the cell's own wavenumber, an expected `1/(C N)` of a lattice's peak for `N` crowns a corner square:
**0.125 for the tall tussock** (`N` 4) and 0.031 for the short, against the lattice's 0.55 and 0.44 today at
its own pitch. Three colours would bring the tall tussock to 0.083 at 81 tiles a class (question 2).

**Worked again at stage 1 (2026-12-16).** Only the corners' patterns stand at a share `1/C` of the
vertices each; a seam's at `1/C²` of its orientation's edges, a cross's at `1/C⁴` of the cells. At any
wavenumber on the cell grid's reciprocal lattice (the old pitch's among them) every vertex's phase is
one, so the expected squared mean of `exp(i k·x)` over a field is the sum of each distinct crown's
squared share over the crowns a cell squared: `(n_c / C + 2 n_s / C² + n_x / C⁴) / N²` for `n_c`, `n_s`,
`n_x` the crowns of a corner's pattern, a seam and a cross and `N` a cell's. With section 3.2's areas,
**0.078 on the tall tussock** (0.98, 0.18 and 0.08 over 16) and **0.025 on the short**, under the 1/(C N)
above because the corners hold only `(cell − d)²` of the crowns. That is an expectation over sets: one
set's value at one wavenumber spreads as an exponential of that mean (a sum of a handful of random
phases), so a set can read 0.2 or more at some wavenumber of the grid; the cases read the mean over many
sets, and the cook (stage 2) can read its own set's and report it. The same sum read as pair distances
is section 3.9's twins, and it stands at every vector of that lattice, the cell's own `(1, 0)`, `(0, 1)`
and `(1, 1)` a cell among them, where today's lattice reads about 0.

### 3.7 What holds each part, and what each would catch

Cases in `domain/flora/tests`, over the pure function and over the placement on a fixture of cells; the
bounds are proposed here and set, as G257's were, between the two states they tell apart on the first run.

| Case | Holds | Fails when |
|---|---|---|
| `sward crowns: a corner-tiled field is regular within a crown's reach and repeats only at the cell's vectors (G299)` | over a 32 × 32 field of 1 m cells coloured by the placement's hash: no two crowns nearer than `d` anywhere, across edges included; `g(r)` within 0.25 of 1 in every 0.1 m bin from `1.5 d` to 1.5 m, exact twins left out and counted (3.9); the structure factor at the old pitch's wavenumbers under 0.1; the mean count a square metre within 2 % of `λ` | today's lattice recipe: the structure factor at `2π/s` reads 0.55 or 0.44 (the case runs both, and prints the old) |
| `sward crowns: neighbouring tiles agree at every edge (G299)` | for every ordered pair of colours, the crowns within `d` of a shared edge are the same crowns in both tiles' frames | a tile picked by its cell's hash rather than its corners: three crowns in ten crowd a neighbour across an edge (3.1) |
| `sward crowns: the density is level across the cell (G299)` | crowns binned by `x mod cell` and `z mod cell` at 0.05 m, every bin within 15 % of the mean | seams or crosses filled short of their count: a dip on the cell's middle lines or at its edges' middles, a grid in the density |
| `sward crowns: a recipe naming no pattern cooks its bytes (G299)` | the forms tests' pins and canonical text of the four forms, unchanged | a field written at its default, or a stream consumed by the lattice path |
| `sward placement: a corner family stands with its cards in every ring (G299)` | near form, card twin and ring 1's card of a cell: one tile index, one position, one rotation; the four cells round a vertex read one colour | the card keeping its free turn, or ring 1 reading another hash |
| `sward cards: a corner tile's planes turn by group (G299)` | the upright planes' yaws over a set spread across eight eighths of a half turn, as G257's card case reads them | planes left on the patch's axes: every card on world X and Z |
| `determinism`: the crown centres of one tile and of the 4 × 4 block, hashed | the same hash from MSVC, GCC and Clang at v3 and v2 | any transcendental or contracted arithmetic in the construction |
| `sward cover`: leaves, triangles and leaf area a square metre over the set | within 2 % of the lattice recipe's | a crown holding a different count in a corner tile |

**As written at stage 1 (2026-12-16, `domain/flora/tests/sward_crowns_tests.cpp`).** One tile set holds
about twenty distinct crowns on the tall tussock, so the first, third and last rows above, read over one
field, are sums over a handful of positions: the 0.05 m bins of one field would each hold a few of those
positions or none, and the structure factor of one set exceeds 0.1 at one wavenumber about one time in
four. Each is therefore read over many sets, each from its own seed, with its bound derived beside it
from that spread:

| Case | Reads | Bound, and why |
|---|---|---|
| a corner-tiled field is regular within a crown's reach and repeats only at the cell's vectors | 32 sets of a 32 × 32 field (tall), 8 of 24 × 24 (short), coloured by the test's own hash | nearest pair `d` everywhere; the old pitch's structure factor, mean over sets and both axes, under 0.15 (expected 0.078 and 0.025, the mean's deviation 0.010 and 0.006; the lattice, today's placement of eight variants on quarter turns, read beside it over 0.3); the same mean at the cell's own `(1, 0)`, `(0, 1)` and `(1, 1)` a cell under 0.15, printed beside the lattice's; the exact twins a crown at `cell` and at `√2 cell`, by the region it came from, within 5 %, 10 % and 20 % of 2, 1 and 1/4 (3.9; the fewest, the short tussock's 1,600 seam crowns, spread 0.022); `g` with the twins left out within 0.25 of 1 in 0.1 m bins from `1.5 d` to 1.5 m (a twin's own exclusion disc keeps about 0.12 of its bin's pairs out on the tall tussock) |
| neighbouring tiles agree at every edge | 4 seeds, every pair of tiles sharing an edge's colours, both orientations | the crowns within `d/2` of the edge (held and known) the same in both frames within 10⁻¹² m; `d` across the edge |
| the density is level across the cell | 1024 sets (tall), 256 (short), every tile | crowns a cell within 2 % of `λ`; the corners within 3 % of their area's, the bands within 5 %; 0.1 m bins in `x` and `z` within 25 % (the fill's own crowding at its walls is estimated at up to 15 %, a cross left empty takes 60 %) |
| a recipe naming no pattern cooks its bytes | the two tussocks' canonical text with the fields spelled at default; the lattice's crowns | the same text, none of the five names; one lattice crown a square; the forms' and the family's existing pins unchanged |
| the pattern's fields roundtrip and are refused by name | one corner recipe | each refusal by name, `d` over 0.32 of the cell and a clump radius of 0 among them; with clumps, the hard core holds and offspring appear |
| the tiles' crown centres have a cross-compiler pin | 16 tiles of both tussocks at one seed, and their lattices | MSVC's fold, taken on the first run |
| a corner tile's leaves follow its crowns | the tall tussock's 16 tiles, fitted off | each tile's leaves `between + crowns × per crown` as G265 keeps them; leaf area a leaf within 2 % of the lattice's |

**As first run (2026-12-17, msvc-debug, x64 v3), every case green but the pin, red by design.** The
old pitch's structure factor, corners against the lattice: 0.057 against 0.549 (tall) and 0.017 against
0.446 (short); at the cell's wavenumbers 0.035 against 0.0018 and 0.011 against 0.00007, the lattice's
own period being the cell. The twins a crown at the cell 1.22 (tall) and 1.60 (short). Crowns a cell
3.980 of 4 and 15.992 of 16, of which the seams 0.689 and 0.471, the carried share 0.009 and 0.005 and
the short 0.0005 and 0. Leaf area a leaf 0.002794 against the lattice's 0.002771 m² (0.8 %). The pin is
the fold 5509679331211496202, which GCC and Clang have not yet reproduced (the join's containers).

The row's acceptance beyond the cases is the coordinator's: a fixture of one tussock species painted full
over a field of cells, the pair statistic read from the cooked instances, a top and a standing view opened,
and the frame's time on it against today's, interleaved with watts.

### 3.8 The stages

1. **The pattern** (the solve, `sward.h`'s pure function and the recipe's fields, the first four and the
   last two cases of 3.7). Needs nothing; places nothing differently, and cooks the bytes it did for every
   recipe that names no pattern. **Written 2026-12-16, built and run 2026-12-17** (3.7), with section
   3.2's seams corrected and the cases read over many sets (3.7). **It ends with section 3.9's
   finding**: in a cell of 1 or 2 m no form of this stage's size keeps the repeats at the cell's
   vectors under what an eye finds, so the construction stays as written, d is capped at 0.32 of the
   cell, the cases count the twins, and the choice goes to the owner with question 2.
2. **The tiles placed** (`tools/sward-cook.ps1` cooking a family's sixteen tiles a class with `corners`,
   the placement's colours, no turn, the cards with their near forms, the cards turned by group; the
   placement and card cases). Needs stage 1. Then the fixture, the views and the frame pair.
3. **The classes nested** (a tussock form's lower classes as rank-prefixes of the full class's crowns, so
   ring 1's pick draws a subset of the inner ring's crowns). Needs stage 2; meets G275 where it thins.
4. **The ground's period** (question 3), if taken. Needs stage 2.

### 3.9 The twins at the cell's vectors (stage 1, 2026-12-16)

**What the pattern repeats.** A crown is a function of the key it was drawn from: a corner's pattern of
its vertex's colour, a seam of its edge's orientation and two colours, a cross of the tile. Wherever the
key recurs the crown recurs at the same place in the cell, exactly a whole vector of cells away. Each of
a crown's four neighbouring cells along the axes and four along the diagonals repeats it with the chance
its key recurs there: `1/C` for a corner's pattern, `1/C²` for a seam, `1/C⁴` for a cross (an axis
neighbour shares two of a tile's colours and a diagonal one one, but each of the tile's four must match).
So the twins a crown at `r = cell`, and as many at `√2 cell`, are

`T = 4 (s_c / C + s_s / C² + s_x / C⁴)`

for `s_c`, `s_s`, `s_x` the shares of the crowns in corners, seams and crosses, and the pair correlation
in a bin of width `w` there is `g = 1 + T / (λ 2π r w)`, less the pairs a twin's own exclusion disc keeps
out of the bin, about `λ 2d w T` (0.12 of the bin on the tall tussock at `w` = 0.1 m). On the tall
tussock as built `T` = 0.98 + 0.18 + 0.08 = 1.24, so `g` is 1.49 at 1 m and 1.35 at 1.41 m: the 0.49 of
its crowns in corners' patterns stand on half-full 1 m lattices, the rows the row exists to remove, at
another pitch. On the short tussock `T` = 1.61 but `λ` = 16, so `g` is 1.16 at 1 m. This is section
3.6's residual read as pair distances, and the field case now counts it (3.7).

**The peak held.** No source read states a value of a tussock stand's own `g` near 1 m. Hovanes and others
(2018) and Dickinson and Norton (2011), both read on 2026-12-24, say only where a stand is clumped beyond
chance: a narrow band at 0.6, 0.8 or 1.1 m in 3 of 18 plots, and some scale to 3 m in 8 of 15, with no
height given in the text and no pattern that held from plot to plot. So a real stand can carry a peak
near 1 m, of a height not read; it has no exact repeat at all. The bound is
therefore worked from what one view could tell from chance: a standing view takes in about a 10 × 10 m
stand, 400 tall-tussock crowns, whose own estimate of `g` in a 0.1 m bin at 1 m rests on about
400 × 2.51 / 2 = 500 pairs and wanders by `1/√500` = 0.045. **`g − 1` at most 0.1 at the cell and at
`√2` cells**, about twice that, is a repeat one view cannot tell from a random stand's noise. It bounds
the eye's statistic, it is not a source's number, and it is the owner's to set otherwise.

**The forms, worked by hand.** At the tall tussock's `d` = 0.30 (`λ` = 4), and at `d` = 0.45 at the
least spacing the cover allows it, 0.63 m (`λ` = 2.5). "On rows" is the share of crowns drawn from a
vertex's or an edge's colours; the cooked area a density class is what the meshes' bytes follow at the
recipe's blades a square metre, against today's eight 1 m² variants. Form (d) keeps of a corner's
pattern only the crowns within `d/2` of the two edge lines through its vertex, which the neighbours must
know, and draws the rest of the corner from the tile's own stream against what it knows: a crown `d/2`
or more inside both lines is `d` or more from every crown another cell draws alone, since those keep
`d/2` off every edge too.

| Form | Cell | Tiles a class | Cooked area a class | `d` 0.30: on rows, `T`, `g − 1` at the cell and at `√2` cells | `d` 0.45: the same |
|---|---|---|---|---|---|
| (a) two colours, as written | 1 m | 16 | 16 m², 2 × today's | 0.67, 1.24, **0.49, 0.35** | refused: holes (3.2) |
| (b) three colours | 1 m | 81 | 81 m², 10 × | 0.67, 0.75, **0.30, 0.21** | refused |
| (c) two colours, a cell twice as wide | 2 m | 16 | 64 m², 8 × | 0.77, 1.55, **0.31, 0.22** | 0.70, 1.38, **0.44, 0.31** |
| (d) a corner's inner crowns drawn per tile | 1 m | 16 | 16 m², 2 × | 0.51, 0.96, **0.38, 0.27** | refused |
| (d) with three colours | 1 m | 81 | 81 m², 10 × | 0.51, 0.54, **0.22, 0.15** | refused |
| (d) in a 2 m cell | 2 m | 16 | 64 m², 8 × | 0.28, 0.69, **0.14**, 0.10 | 0.40, 0.85, **0.27, 0.19** |
| (d) in a 4 m cell | 4 m | 16 | 256 m², 32 × | 0.14, 0.49, 0.05, 0.03 | 0.21, 0.60, 0.10, 0.07 |

**Why no form in a 1 m cell holds.** Any tiling whose neighbours agree keys every crown within `d/2` of
an edge by that edge's or its vertices' colours, since the cell across has to know it: `2d·cell − d²`
of the cell, 0.51 of the tall tussock's crowns. Each repeats at least `4/C²` times at each distance, so
with two colours `T` is at least 0.51 + 0.49/4 = 0.63 and `g − 1` at least 0.25 at 1 m whatever the
form; with three, 0.25 and 0.10, on the bound, at 81 tiles. Only a wider cell shrinks the band, whose
share falls as `2d/cell`.

**The finding.** The least form that holds at both distances is (d) in a 4 m cell, 0.05 and 0.10 (the
second on the bound): sixteen tiles of 16 m² a class, 32 times today's cooked area, with the corner's
pattern split and the recipe's `cell_m` (1 or 2 today) widened. That is more than this stage, so stage 1
ends here: the construction as written, `d` capped at 0.32 of the cell, the cases counting the twins
against `T`, and the choice (a wider cell and its bytes, more colours, or crowns that are not cooked into
a tile set at all) put to the owner with question 2.

## 4. Questions for the owner

1. **Clumps past a crown's reach.** The sources agree that tussocks are evenly spaced close up; farther
   out one study found clumps that disappeared once the density was allowed to vary from place to place.
   (a) Evenly spaced close up and random farther out, with the meadow's painted and mosaic density giving
   the larger variation: the stand looks even, never patterned. (b) The same with a share of crowns in
   small clumps (for example 0.3 of them within 0.35 m of another): a lumpier, more broken stand, at no
   cost in triangles. **Recommended: (a) as the default**, with (b) a field a recipe may set, judged on
   the fixture.
2. **How many corner colours.** (a) Two: sixteen tiles a density class, about 8 to 10 MB more a class than
   today's eight variants; each corner's arrangement of crowns recurs at about half the vertices, so on
   the tall tussock (4 crowns a square metre) a patient eye might find the same few crowns twice in a
   field. (b) Three: 81 tiles a class, about five times the tiles of (a) in memory and cook time, the
   recurrence a third rarer. **Recommended: (a)**, and (b) only if the fixture shows a recurring
   arrangement from a standing eye. **Withdrawn at stage 1 (2026-12-16):** section 3.9 works that (a)
   puts about half the tall tussock's crowns on half-full 1 m lattices, `g` 1.49 at 1 m, and (b) 1.30,
   both over the 0.1 held there; the forms that keep under it need a 4 m cell at 32 times today's cooked
   area. The question is now which of 3.9's forms, or crowns not cooked into a tile set at all.
3. **The far ground's repeat.** Past ring 1 the ground is one tile's top view repeated every metre, so a
   tussock meadow seen from a hill shows its crowns' picture on a 1 m grid. (a) Keep it (no cost). (b) Bake
   the tussock layers' image over a 4 m block of tiles: the repeat every 4 m, the layer's image sixteen
   times the texels (about 0.35 MB to about 5 MB a layer for its four maps, compressed). **Recommended:
   (b) for the tussock layers only**, decided with the view from above after stage 2.
