# A far tile at twice the cell (W195)

Roadmap W195, under W194 and beside [W253's tiles](water-tiles.md); the design is [water_state, "Level of detail"](../subsystems/water_state.md#level-of-detail). This page grounds the seam between a tile of cells and a tile of cells twice as wide, says what is written of it, what each part of it holds and against what bound, and what it saves by count. **It is built and its cases have run** (2026-12-24, `msvc-debug`, no device): a figure below is derived or counted unless it says it was run, and none is a time. The card has no tiles yet, so this is the CPU reference's half, the law the card's form will be held to.

It is **off by default**: `water_live.tiles.coarse_m` is 0, and then no tile is coarse and no byte of any state moves.

## What was read, and how far

No source code was opened to learn a scheme.

| source | read | licence as its page gives it | what is taken |
|---|---|---|---|
| Ghazizadeh, Mohammadian, Kurganov, "An adaptive well-balanced positivity preserving central-upwind scheme on quadtree grids for shallow water equations" (arXiv 1911.12002) | the text through its section 3.7 and the first examples, by a fetch tool's reading of it, not the last 18,000 characters | arXiv's own distribution licence | the coarse cell takes the mean of its two sub-faces' fluxes (its (3.6)); at rest the flux and the source cancel on each sub-face apart (3.6's section, (3.21) and (3.24)); one step length, the least over all cells (3.7); a parent is its children's mean and the level, not the depth, is what is carried between levels (its adaptation step); neighbours differ by one level at most |
| Berger, George, LeVeque, Mandli, "The GeoClaw software for depth-averaged flows with adaptive refinement" (arXiv 1008.0455; Advances in Water Resources 2011) | sections 2 and 4, the same way | arXiv's own distribution licence | between levels interpolate the surface and subtract the fine bed, or refining makes waves on still water; a coarse bed is the mean of the fine beds; near a shoreline their refinement may add water, which this page's does not |
| Mandli, Dawson, "Adaptive Mesh Refinement for Storm Surge" (arXiv 1401.5744; Ocean Modelling 2014) | section 2.1, the same way | arXiv's own distribution licence | the coarse cells beside a fine grid are adjusted afterwards so the mass is kept: the correction this page does not need, since its coarse face never has a flux of its own |
| Hundsdorfer, Ketcheson, Savostianov, "Error Analysis of Explicit Partitioned Runge-Kutta Schemes for Conservation Laws" (arXiv 1310.7168) | sections 2, 3.1, 5.2, 5.4.1 and 6, the same way | arXiv's own distribution licence | with cells of two step lengths side by side (Osher and Sanders' first scheme) the interface is one order less consistent in a step, still first order over a run; written in fluxes with first-order upwinding its interface error is of order one after a step |
| Bakhvalov, Surnachev, "On the order of accuracy of finite-volume schemes on unstructured meshes" (arXiv 2404.04157) | sections 2, 3 and 5, the same way | CC BY 4.0 | the basic finite-volume scheme still converges at first order on meshes refined from an uneven one, though a local reading of its error at an uneven face does not go to zero |
| Popinet, the Tohoku tsunami on a quadtree (Natural Hazards and Earth System Sciences 12, 2012) | the abstract | CC BY 3.0 | nothing; that the well-balanced reconstruction this engine uses has been carried to a quadtree is his 2011 paper's abstract, seen in a search result |
| Liu, Zhao, Gan, Xu, a gas-kinetic scheme with mesh refinement (arXiv 2508.14216) | the text, and its licence only then | CC BY-NC-ND 4.0 | nothing, by the project's rule on noncommercial sources |

**Not read**, and cited for nothing but their names: Osher and Sanders (1983), Pascal (2007, on the upwind scheme over uneven cells) and Popinet (2011), whose pages refused the request; Berger and Colella (1989) and Berger and LeVeque (1998), the origin of the flux correction, not opened; Audusse et al. as [water_state](../subsystems/water_state.md#sources-and-how-far-each-was-read) already gives it.

## The seam

The step is the one the tree has, `water_state::Solver`: first order in space, the hydrostatic reconstruction, the central-upwind flux, the film's push. Nothing of it changes, and the seam adds two things to it.

**The face at a seam is a face of the fine grid.** The fine tile's halo cell holds the coarse cell beside it: its bed z_c (the mean of its four fine beds), its depth and its momenta, the same in both of the fine cells that stand in it. The fine tile's step then computes that face as it does any other.

**The coarse face takes the sum the fine side sent.** `water_state::join_faces` adds the two fine faces' fluxes and halves them, a flux a metre over a face twice as long, and the coarse tile's step takes that in place of a face of its own (`Inputs::edge_faces`). It is the numbers the fine side used, never a second reckoning, so there is nothing to correct afterwards.

What follows, each with its case in `systems/water_live/tests/tile_levels_tests.cpp`:

- **No water is made or lost.** Over a sub-step dt a fine cell loses dt / dx · F of depth over dx², and the coarse cell gains dt / (2 dx) · (F₁ + F₂) / 2 over 4 dx²: dt dx (F₁ + F₂) both times. "Exact" means to the solver's arithmetic: halving is exact in binary, the sum rounds once and the update as every cell's does, so an area's volume changes by its sources and sinks alone within (6 s + 32 c + n) eps V over s sub-steps, c layings of the pages and n cells, eps 2⁻⁵³. The momentum's flux is shared the same way, each side less its own reconstructed pressure.
- **A lake at rest stays at rest.** At the seam both sides reconstruct η − max(z_f, z_c), the same number, over the higher bed; two equal states at rest have a flux of pressure alone, which the correction cancels. Where the heights are binary fractions that is to the bit, velocities zero; where they are not, it is the reference's own bound on one grid, 1e-13 m and 1e-11 m/s.
- **No cell gives more than it holds.** The coarse cell's reconstructed depth at the seam is at most its own, and every tile's step is the length the fine cell allows, half what the coarse one would bear. A dry coarse cell stands on z_c, so it passes nothing: a halo on the ground's own bed there, or on one interpolated between the two cells, would hold water the coarse cell has not got.

**What the constant ghost costs.** The centres either side of the seam are 1.5 dx apart, and the halo reads the coarse cell's level as if it stood dx away. Where the surface falls S a metre the seam pushes a quarter of g h S dx too hard on one side and as much too little on the other: nothing in sum, and a level out by S dx / (4 (1 − Fr²)) at the seam's own cells, 0.35 mm on a reach of 1 in 256 at 0.25 m cells. The same order is in the scheme itself, which is first order everywhere. The better ghost, a third of the fine cell's level and two thirds of the coarse one's, removes it on a plane surface, and is not taken: at a front it overshoots what the coarse cell holds unless limited, and its place is the second-order form (W199), whose reconstruction it belongs to. A thin sheet has the coarser answer too: a film shallower than the fall between the two centres is pushed by the fine cell's width (ADR-0086's cap).

**What a coarse tile loses, by wavelength.** A coarse tile is not the same water seen from further off. The scheme is first order: a wave at speed c spreads as if by a diffusion c (Δ − c dt) / 2, Δ the cell, so a wave of N cells keeps e^(−2π² (1 − ν) / N) of its height over each wavelength it runs, ν = c dt / Δ (*derived*, the upwind scheme's modified equation; the tile's flux takes each of the two waves upwind). Over one tile of 16 m, on 0.5 m of water at a 60 Hz step:

| wavelength | in fine cells, in coarse | height kept on fine cells | on coarse cells |
|---|---|---|---|
| 32 m | 128, 64 | 94 % | 87 % |
| 16 m | 64, 32 | 77 % | 56 % |
| 8 m | 32, 16 | 35 % | 10 % |
| 4 m | 16, 8 | 1.5 % | 0.01 % |

So a wave under about thirty coarse cells is half gone or worse within a tile, a wave under two coarse cells (1 m here) cannot be held at all, and what is lost does not come back where the water goes fine again. It lags a little too, by (kΔ)² (1 − ν)(1 − 2ν) / 6 of its speed: 2 % at sixteen coarse cells. **Little is thrown back at the seam**: with still water under it each of the two waves takes its flux from its own upwind side alone, whatever the two cells' widths, so the change of cell reflects nothing to first order in the wave's height; what is reflected is of the order of the height over the depth, and over a sloping bed the constant ghost's own error, above. The case below holds one long wave, of 64 coarse cells, and says nothing of the short ones.

**One step length for every tile.** A sub-step's length is still the least any awake cell allows at the fine cell's width, so the seam has one time on both sides and no face waits for a sum over several sub-steps. Stepping the coarse tiles every other sub-step would halve their count again; the design puts it after this row as a switch of its own (W198), and the fourth source above says what it must show, since it is where the interface loses an order. A tile **at the area's own cell** may be stepped less often (W436, 2026-12-25, off, not yet built or run), its seam taking such a sum in the form above: [water-tiles](water-tiles.md#a-tile-nobody-observes). A coarse tile and the tiles beside it are not among them.

## A tile that changes level

- **Four cells to one** (`water_state::coarsen`): the means of the bed, the depth and the momenta. The water and the momentum are kept; the velocity is the four's mean weighted by depth, so it is inside their range and energy of motion can only fall.
- **One cell to four** (`water_state::refine`): the coarse cell's water at one level over its four beds, the lowest filled first, at the coarse cell's velocity. The water is kept to 32 eps of it, the momentum but for cells left under the dry depth (1e-9 m), and no velocity is new. A lake at rest taken coarse and fine again is the lake to the bit in binary heights, its shoreline too.
- **What stirs.** A coarse cell the shoreline runs through holds its water on the mean of its beds, which stands over the lake's level by e, the mean of what its dry cells rise above it; under three quarters of the bed's fall inside the cell. On that bed no water a cell can hold stands at the lake's level there, so taking such a tile coarse sets the shore moving, by at most g e² / 2 a unit of area. A case bounds the motion by twice that. On its beach of 1 in 16 e is 4 mm. On a steep bank it would not be small: a bank 2 m high inside one coarse cell, half of it lake a metre deep, leaves half a metre of water standing half a metre over the lake, which then runs down into it. Such a tile stays fine ("What the ground must be", below). Going fine again stirs the same cells the other way: at the coarse grid's rest such a cell holds less than the lake does there, so it is laid under the lake's level and fills.
- **What it could flood.** A ridge narrower than a coarse cell is lowered to that cell's mean, so a dyke one fine cell wide would stand at half its height, and a lake held behind it on fine cells would run over it, for as long as the tile is coarse, once its level is over that half. The water would be kept and be in the wrong place, and still be there when the tile goes fine. No choice of the coarse bed mends both this and the shore: a bed lowered so that a part dry cell stands at the lake's level opens the dyke further. So the ground decides, next.

**Twice in two steps.** `coarsen` of what `refine` laid is the coarse cell again, to rounding, but for the momentum of cells left under the dry depth, so a tile sent to and fro loses its detail once and not each time. The hysteresis is what keeps it from being sent.

While a tile is coarse its coarse cells are its state. Its pages, the fine cells everything else reads (the drawing, the reduction, a retirement), are laid from them by `refine` at the end of every `advance`, so a reader sees one level over each four cells. `page_depth` is not a coarse tile's to write.

## What the ground must be

(Roadmap W405, 2026-12-25; first built and run 2026-12-27.) **A tile may be coarse only while no coarse cell of its ground rises more than R over the lowest of its four fine cells**: `water_state::coarse_rise`, the mean of the four beds less the least of them, against `water_live.tiles.coarse_rise_m`, 0.05 m by default. A tile with more anywhere stays fine at any distance. That one number bounds both faults (*derived*, and held by two cases of `levels_tests.cpp`):

- **Water stands at most R too high.** A coarse cell over a lake at level L holds the mean of max(bed, L), over L by the mean of what its dry cells rise above it; that is greatest as L comes down to the lowest bed, where it is the rise. So what runs down into the lake runs at no more than √(2 g R), 1 m/s at 5 cm. The other way it is the same bound: a coarse shore at rest, going fine, is laid at most R under the lake.
- **Water passes at most 3 R too low, and at most R too high.** None of four cells stands over their mean by more than three rises (one high cell of four) nor under it by more than one. Two fine cells side by side stand in one coarse cell or in two side by side, so a way over coarse cells that are all under a level is a way over fine cells all under that level and 3 R, and a way over fine cells under a level is one over coarse cells under that level and R. It holds for a dyke along the cells, across them or stepping between them, and for the opposite fault, a gap one cell wide that the coarse bed closes. A straight dyke one cell wide that the rule lets by is at most 2 R high, 10 cm, and loses half of it. The worst let by is one that steps between coarse cells, so that a cell of the way holds one high fine cell of its four: that may be 4 R high, 20 cm, and passes water at 5 cm. The bound is for still levels: water with speed runs up further, on either grid.

**Why the bed alone, and once.** A rule on where the water stands now would have to refuse a tile before a wave reaches its bank and could change its answer with the water; the bed of an area does not change, so a tile's answer is read the first time it is asked and no water that comes later finds a coarse tile it should not. The price is that a steep bank far above any water keeps its tile fine too.

**R is chosen and not derived.** 5 cm is the twentieth of the depth the settling bound allows (W176) for water a metre deep; on a stream 0.2 m deep that bound is 1 cm, and R is five times it. A smaller R keeps more tiles fine and saves less; a larger one keeps fewer, and lets water stand that much higher at a bank and pass a dyke up to three times that under its crest. What it means on the ground: a plane bank of slope S along the cells rises S dx / 2 over a coarse cell, dx the fine one, so at 0.25 m cells it keeps its tile past **1 in 2.5** along the cells and 1 in 3.5 across their diagonal.

**What it keeps fine, by count** (*derived*; a case holds the four):

| ground | tiles kept fine |
|---|---|
| the generated stream of W252, vertical banks of half a metre that stand between coarse cells | 0 of 7 |
| the same stream one fine cell to the side, its banks inside coarse cells | 7 of 7 |
| a lake 256 m square, its outer 4 m a beach of 1 in 4 | 0 of 256 |
| the same, a beach of 1 in 2 | 60 of 256, the rim |

So **a stream between cut banks saves nothing**, unless its banks happen to fall between coarse cells, and it saved little before ("What it saves, by count", below); a wide water keeps all but its steep shores. No surveyed or forest ground has been counted: `TiledArea::ground_fine_count` counts any area, and engine-view's `look` summary gives it as `tiles_ground_fine` for the reach it steps, with the range off too. `kept_fine_count` is the awake tiles past the range that the ground alone kept fine at the last tick.

## Who decides

`TileRanges::coarse_m`, with the hysteresis the wake range has: at the start of a tick, before its first sub-step, an awake tile whose nearest observer is past `coarse_m + hysteresis_m` goes to twice the cell, and one within `coarse_m` goes back. The observers are the simulation's, handed to the tick; never the camera, a frame's time or a card's load. A replay of the ticks takes the same tiles to the same levels at the same ticks. With no observer nothing says which tile is far, and every tile is fine.

The range is read from the tunables `water_live.tiles.wake_m` (64), `.hysteresis_m` (16), `.coarse_m` (0) and `.coarse_rise_m` (0.05) by `water_live::tile_ranges()`, once, when a host makes an area's tiles. A tile an observer woke is retired past `wake_m + hysteresis_m`, so for those `coarse_m` means something only under `wake_m`; past it, it reaches the tiles an event or a need woke.

**A change of level allocates, on the thread that ticks**, as a wake does: the coarse tile's arrays the first time, and in every change a new grid for the tile and for each awake neighbour, whose halo is another. Every tile that crosses the range in a tick changes in that tick, with no limit and no queue. A tick that changes no level allocates nothing, which a case holds.

Some tiles never go: one whose ground is too steep across its cells (above); one the area's edge cuts at an odd cell of the world's grid, since its cells do not pair; every tile of an area a fall lands in, since a foot is a list of fine cells; and a solver that carries quantities takes no given faces at all, since nothing yet says what crosses with the water (the tiles carry none today).

## What it saves, by count

Cells stepped a sub-step are 4,096 a fine tile and 1,024 a coarse one (`TileAccount::cell_steps` sums them). For two areas, with every tile within 64 m awake:

| area | observer | coarse past | tiles awake, fine and coarse | cells a sub-step | of all fine |
|---|---|---|---|---|---|
| a lake of 256 m square (256 tiles) | at (136, 136), a tile's centre | 32 m (`coarse_m` 16) | 21 and 48 | 135,168 of 282,624 | 48 % |
| the same | the same | 48 m (32) | 45 and 24 | 208,896 | 74 % |
| the generated stream of W252, 100 m and 34 cells across (seven tiles) | on its axis at x = 50 m | 32 m (16) | 5 and 2 | 11,560 of 13,600 | 85 % |

**A stream saves little**, since a walker beside it has most of its length within any range that keeps the seam out of sight; a wide water saves half. These are counts of cells and no times. **The seam's own cost**: a side where the two levels meet lays 64 halo cells and joins 64 pairs' worth of four numbers into 32 faces a sub-step; and this reference lays each coarse tile's 4,096 pages once a tick, which a form that draws a coarse tile at its own cells would not.

**Memory, by count of this reference's arrays**, halos left out: a fine awake tile keeps some 25 doubles a cell (20 in its grid, the bed and the roughness it is given, three of pages); a coarse one some 11.5 a fine cell (the pages and the fine inputs stay, and a quarter of 26 is added). It says nothing of the card, whose pool holds no coarse page yet.

## The cases

`domain/water_state/tests/levels_tests.cpp`: four cells to one and back keep the water and the momentum over 4,000 fours; the lake's round trip to the bit, shorelines in; a block of a grid given the faces round it steps to the bit as the grid's own cells, its account closed; what is refused; and W405's two bounds, over 4,000 fours of beds and sixty maps of walls and gaps.

`systems/water_live/tests/tile_levels_tests.cpp`, all with no device: the water over seams with a dam, rain and a change of level under way; the lake at rest to the bit and to round-off; the shore that stirs; **a wave of 2 mm and 32 m across a coarse tile**, both ways through a seam, within 0.064 of its height of the all-fine answer (the scheme spreads a wave by c dx / 2 more on cells twice as wide, which over the tile's 16 m is 0.039 of the height; a coarse cell standing for two is 0.012 more; a quarter over the sum) and with nothing over a hundredth of it thrown back; **a bore** standing within four fine cells of the all-fine one; a shore that wets and dries past the seam, with either side coarse, no depth under zero and the account closed; a uniform reach with no step at its seams, within 1.41 mm of the all-fine depth; a flux edge a coarse tile shares with a fine one, each letting in its half of the discharge; the observers' levels and their hysteresis; the tiles that stay fine; the bytes with the range at 0; and the same walk twice, with no allocation in a tick that changes nothing. W405's three (first run 2026-12-27): a lake against a bank 2 m high and a lake behind a dyke one cell wide, each past the range, each the all-fine answer and at rest to the bit, each run beside the same tile with the rule lifted, where in the first a cell comes to stand 0.96 m from the lake's depth in 2 s and in the second 7.64 m³ crosses the dyke in 10 s, all of it still there once the tile is fine again; and the counts above. The two cases of a lake at rest through a seam lift the rule, since their beds' lumps are over it.

**What fails without W405's rule** (2026-12-27, each edit taken out by hand): with the ground not asked before a change of level, the far tile goes coarse and both the bank's and the dyke's cases fail, the lake's cells up to 0.96 m off and 7.64 m³ over the dyke; with the kept tiles not counted, the same two fail on their count alone; with a cell's rise read from zero and not from its lowest bed, the bound's own case fails and so does the count, where flat ground off zero is refused.

**The reach's 1.41 mm is an allowance and not a derived bound.** Two of its three parts are derived: a level laid flat over two fine cells is S dx / 2 off each, 0.49 mm, and the seam's push S dx / (4 (1 − Fr²)), 0.35 mm. The third, how much more the coarse cells' own first-order error is than the fine ones', is not. What the case allows is one fine cell's fall over 1 − Fr², a round figure 1.7 times the two together, chosen before any run.

**What the cases gave** (2026-12-24, `msvc-debug`):

| case | run | allowed |
|---|---|---|
| the reach, at most apart over its 30 s | 0.776 mm | 1.41 mm |
| the wave, of its height: the crest in the tile, past it, left behind | 0.0323, 0.0284, 0.0009 | 0.064, 0.064, 0.01 |
| the bore's middle at 24 s, all fine and through the tile | cell 347 and cell 347 | 4 cells apart |
| the lake over an inexact bed: level, speed | 2.2e-16 m, 2.0e-15 m/s | 1e-13 m, 1e-11 m/s |
| the stirred shore's energy of motion | 2.9e-5 m⁵/s² | 3.0e-4 |
| the shared flux edge, a second's inflow a tile | 3.2 and 3.2 m³ of 6.4 | half each, to 1e-9 |

The shore's cells that wet and then dry were 11 with every tile fine, 5 with the beach coarse and 12 with the floor coarse. A reckoning apart from the engine, the page's formulae written again in one dimension before any run (2026-12-23), had given the same figures for the reach, the wave, the bore and the shore.

## Not yet built

- **What would turn it on.** Pictures, for the owner's look at the photoreal bar: a shore seen across a seam, a wave train crossing one, and a tile changing level while watched; and a flight past a wide live water with the range off and on. None can be made before the card steps tiles and a coarse tile is drawn.
- **The card's form**: coarse pages, the seam's halo and the join of the faces, held to this reference.
- **The memory by card and the water's lines in the frame budgets**, the rest of the row: the count of tiles a card's pool holds, and `content/budgets/` once a live scene is among the flights.
- A coarse tile drawn at its own cells, and its reader's rule at a seam.
- **A coarse tile with a shore may never settle**, nor a steep, shallow reach. A level constant over four cells differs from the baked one by up to half a fine cell's fall, over W176's millimetre from a slope of about 1 in 125 at 0.25 m cells where the depth is under 2 cm; and every lake's edge and stream's bank steeper than that has cells so shallow, which at the coarse grid's rest hold less than the baked answer or nothing. A tile an observer woke is still retired by the observers leaving. **One an event or a need woke is not**: fine it would have settled and slept, coarse it steps on until an observer comes near, so there the range costs work and saves none. Water it holds over the baked answer near a sleeping neighbour also wakes that neighbour, which goes coarse in its turn. Settling needs a rule of its own for a coarse tile (its shore cells left out of the reading, or the tile taken fine to settle) before the range may be on by default.
- The count of the tiles a surveyed or forest stream and lake keep fine under W405's rule, and R settled on it.
- Third and later levels, a second-order ghost (W199), and stepping the coarse tiles less often (W198; W436 does so for tiles at the area's own cell alone).
