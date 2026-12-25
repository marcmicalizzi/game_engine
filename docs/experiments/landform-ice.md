# Landform, the ice: the grounding (W104 stage C, W106 stage D, W126 stage E, W127 stage F)

2026-11-10 to 2026-11-12. This page backs the ice age of `domain/landform`
([landform, "Ice"](../subsystems/landform.md#ice)): the published model the glaciers follow,
what was read of each source and how far, the rules that are this solver's own closures, and
what each stage measured. It was split from [the solver's grounding page](landform.md) by
W127, when the two together passed a page's ceiling: that page keeps the rivers, the slopes,
the flood, the constants, the measurements and the pictures; this one is the ice, stage by
stage, the newest last. **Read**, **abstract**, **secondary** and **not read** mean what they
mean there ([status of each source](landform.md#status-of-each-source)).

## Stage C (W104): the model

### Ice: the sources

| What | Form used | Source |
|---|---|---|
| The model | Valley glaciers in the stream-power form: the ice flux a point passes on is what its catchment made less what melted, routed down the steepest descent; erosion E = K_g A_i^m S^n with the rivers' m = 1/2 and n = 1, solved by the same implicit scheme; the slope is the ice surface's | Hergarten 2021, *Earth Surf. Dynam.* 9:937–952. **Read** (the publisher's full text, through a fetch that answers questions of it: the first 100,000 of its 121,691 characters, so not its conclusions): equations 13, 14, 19 to 28 and section 6 as that reading gave them. Its extraction garbled fractions, and the reading says where it inferred |
| Ice made and melted | p_i = p min((H − H_e) / (H_f − H_e), 1), H_e the equilibrium line and H_f the height at which all precipitation is ice; negative below the line | The same, equation 23. `full_m` 500 m is H_f − H_e of its example (8 and 10 units of 250 m). Its sum (equation 21) is over every donor; whether a negative flux is clipped the reading could not say. **This solver's**: bare ground below the line loses nothing, and a point the glacier covered last step passes its loss to the glacier; and a second slope below the line, `melt_m` 250 m. That ice melts about twice as fast with depth as it gathers with height is the published balance ratio of glaciers, near enough to be an authoring default and not a figure: the ratio here is 2, where a worldwide mean is 1.75 (Rea 2009, as cited in the paper named next, not opened) and Oien, Rea, Spagnolo, Barr and Bingham 2022 (*J. Glaciol.* 68(268):357–368, doi:10.1017/jog.2021.100, **read** 2026-12-24 to its first 100,000 characters, CC BY 4.0) hold that the mean of so skewed a set is no measure and give the median, 1.56. At 1.56 `melt_m` would be 320 m. The 1.75 is **second-hand**, and neither figure pins the default |
| A glacier's width | w ∝ A_i^0.3: width to length 0.6 (Bahr 1997) times a catchment's length to area 0.52 (Prasicek et al. 2020) | Hergarten's equations 10 to 13, **read**; Bahr and Prasicek **secondary**, through him. He says the relation "is not directly derived from data but is consistent with them". The prefactor is his unity in grid spacings and has no physical value there: `width_m` 500 m at one square kilometre of flux is **authoring**, set so a 10 km² glacier is a kilometre wide |
| Thickness | A fixed part of the width | The same, section 6: he derives h from the flux and the slope (his equation 40) and adopts h ∝ w as simpler, 0.05 in his units, "about 0.25" in metres. `thickness_ratio` 0.25 |
| The swath | The erosion acts over a band about the line, each point of it with an effective flux A^ε A_i^(1−ε), ε = 0.25 "a safe choice"; "the U shape is introduced by the swath construction rather than predicted" | The same, section 3 and equation 22, **read**. His band is the donors within half a width of a point down the line. Stage C took every point within half a width whose bed is not above the ice, donor or not, which is what dug the trench at a held edge; stage E went back to his donors and kept the clip on the bed's height, which is this solver's, to keep a band from climbing a wall the ice does not reach ([the held edge](#the-held-edge-counted-and-mended)) |
| Hanging valleys and overdeepening | The slope is that of bed plus thickness, so a tributary meets a trunk at the trunk's ice and a bed may be cut below its receiver's where the ice thins; "overdeepenings, hanging valleys, and steps at confluences at least qualitatively" | The same, section 6 and the abstract, **read**. Here the thickness enters as a rise in the point's base level, weighted by the ice's share of its stream power beside the meltwater's (his equations 24 to 28, K_eff) |
| The ice's erodibility | K_g of 1 and 2 times the rivers' | The same, its figures 4 and 7. `erodibility` 2 |
| What the form cannot do | "The model will even fail completely, e.g., for piedmont glaciers"; width and thickness "rely on empirical scaling"; it "cannot predict under which conditions U-shaped valleys occur or how flat they become" | The same, section 8, **read**. Measured here: 0.73 by the stated measure, a parabola |
| A trough's section | A power law y = a x^b, b near 2; and the flow across a section that makes it | Svensson 1959 and Harbor 1992 (*GSA Bull.* 104:1364). **Not read**: named as what the measure is compared with and as what is missing |
| Till | What the ice carries is laid where the ice melts, in proportion to the melt, to no more than the ice's thickness | **This solver's**; no source. Hergarten's section 5 has a sediment law for ice (K_d,g, K_t,g) which he calls "rather based on intuition than on real-world data", not taken |

Leads that were not used, so nobody looks again: a shallow-ice solve (Kessler, Anderson and Briner
2008; Egholm et al. 2011; Braun, Zwartz and Tomkin 1999, none read) needs steps of hours at this
spacing or a coarser lattice of its own; a perfectly plastic profile (Nye 1951; Benn and Hulton
2010, none read) gives a thickness and no velocity, so its erosion would need the balance flux
anyway. Hergarten's form was taken because it is that balance flux with a published erosion law
on it.

## Stage D (W106): the sources, and the design that is not built

2026-11-11. Stage D set out to give the ice its basins, cirques and moraine ridges, and was cut
by the night's clock to what it could finish: the trough's section checked against the published
form, two checks restated from what the model does, the ground drawn by the renderer, and **the
rules below written as the design for the pass that builds them. None of the three is in the
solver.** The reading was by search extract and abstract for most of it (the publishers' PDFs
would not decode through the fetch, and two are scans), and the table says so line by line: a
number marked secondary is to be read at its source before a world pins it.

### A trough's section: the sources

| What | Form | Source |
|---|---|---|
| The form | Each side of a glacial valley's cross-section as y = a x^b, x from the centre line, fitted in logarithms by least squares | Svensson 1959, *J. Glaciol.* 3(25):362–363. **Read** (the note's text on the publisher's page; its equations are images, so its numbers were not): the exponent of his valley, Lapporten, "deviates only slightly" from 2; "The close agreement with a parabola is, however, evident"; and his own caution that one valley is no general conclusion. The fitted exponents, 2.045 and 2.177, are **secondary** (a search extract of a paper that quotes them) |
| Its range | b from 1.5 (a semicubic parabola) to 2.0, rising with the intensity of erosion | Graf 1970. **Abstract** ([stage E](#the-troughs-section-on-the-mended-ice)) |
| The fluvial end | An exponent of 1 is a V; mean exponents of 1.28 and 1.54 for fluvial and glacial end-member topography | Prasicek, Larsen and Montgomery 2015, *Nat. Commun.* 6:8028. **Secondary** (a search extract) |
| What makes it | The erosion's pattern across a section under a sliding glacier, starting from a V | Harbor 1992, *GSA Bull.* 104:1364–1375. **Not read**: the one copy found is a scan the fetch could not decode. Known only from a later paper's line that his model assumed a quadratic section |

**The measure is the exponent.** A section y = a x^b is 2 (y/a)^(1/b) wide at height y, so its
width half way up over its width at the top is (1/2)^(1/b): a V 0.5, b = 1.5 gives 0.63, a
parabola 0.71, Svensson's 2.18 gives 0.73. Stage C's glacier measured 0.73 and its river 0.56,
which is **b = 2.2 and b = 1.2**. So stage C's "a trough is a parabola, not a U", which it counted
as a shortfall, named the published description of a trough: Svensson's question was whether a
glacial valley is a parabola, and his answer was yes. The test's bounds are now the exponents'
(the river's under 1.5, the glacier's 1.5 or more), where they were "a tenth above the river's".
**That does not show the solver's ice makes a trough**: the test valley's 2.2 turned out to be a
trench against the region's held edge ([what a first attempt measured](#what-a-first-attempt-at-the-basins-measured)),
and with the edge mended on the glacier's line the same valley measures 1.45, under the range.
**What the reels show that the model lacks is a level floor, and in a real trough that floor is
mostly not rock**: it is the fill of a basin the ice dug below the river's grade, flooded when the
ice left and filled by the lake's sediment and the outwash. The solver has the flood and the
fill; it has no basin to fill, which is the next section.

### The basins the ice digs: the sources and the rule

| What | Statement | Source |
|---|---|---|
| What an overdeepening is, and what limits it | Glaciers carve their beds below the local base level; "water, ice and sediment" must then climb an adverse slope, and how well they do depends on that slope's gradient against the ice surface's; an adverse gradient over 11 times the surface's may hold a subglacial lake; the authors suppose the geometry tends to one that keeps the ice flowing efficiently | Cook and Swift 2012, *Earth-Sci. Rev.* 115:332–372. **Abstract only**, through a search extract; the repository copy is larger than the fetch takes. Its sections on where basins form (confluences, the equilibrium line) were **not read**. A bound of about 11 is also Alley et al. 1998's (next row), **read**: steeper than that and the water turns back |
| The limit as a number | Above an adverse bed slope of about 1.2 times the ice surface's slope for air-saturated water and 1.7 for pure water, water climbing the slope supercools, its channels freeze shut, sediment stays, and the bed is shielded; the "classic" ratio is 1.6. Of 147 overdeepenings few are deeper than Werder's *own* formula allows, but **most would be deeper than the classic ratio allows** | The 1.2 and 1.7: Alley, Lawson, Evenson, Strasser and Larson 1998, *J. Glaciol.* 44(148):563–569, after equation 9, **read** 2026-12-24 (the publisher's scan, its text poor; no redistribution without leave), so **second-hand**: Röthlisberger and Lang 1987 and Hooke 1991, as cited there, not opened. The 1.6 and the 147: Werder's abstract EGU2016-9243, **read** that day (CC BY 3.0); his paper (*Geophys. Res. Lett.* 43) was refused. So `adverse_slope` 1.5 is inside the classic range, and by his count real basins often pass it. Alley et al. 2003 **not read** |
| Where the bed is dug | Erosion in proportion to the ice discharge a unit of valley width carries digs "a parabolic divot" in the long profile, deepest under the equilibrium line; the upper step of real profiles appears only when the tributaries of the head are given as a width | Anderson, Molnar and Kessler 2006, *J. Geophys. Res.* 111:F01004. **Secondary** (search extracts of its summaries; no abstract was reached) |
| Steps and hanging valleys | Among the models that make U-shaped valleys and overdeepened long profiles from erosion by sliding | MacGregor, Anderson, Anderson and Waddington 2000, *Geology* 28:1031. **Not read**: named by a paper that cites it. MacGregor et al. 2009 (headwalls) and Rea 2009 **not read, not reached** |
| What the stream-power form says of it | "With this extension, overdeepenings, hanging valleys, and steps at confluences can be simulated in an at least qualitatively reasonable way"; nothing on what bounds a basin's depth, on cirques or on moraines; the model "is not able to predict ... under which conditions glacial erosion is more efficient than fluvial erosion" | Hergarten 2021, sections 8 and 9: the end stage C had not reached, **read** through the same fetch. With it the paper is read whole |

**Why the solver digs none today.** Under ice a point's base level is its receiver's bed raised
by the ice's share of the step in thickness to the receiver, so the update drives the ice's
surface level *between a point and its receiver* and never past: a bed goes below its receiver's
only where the ice is thinner there, by that much at most. Thickness goes with the flux to the
power 0.3, so it falls downstream only in the ablation zone, slowly, and there the erosion's power
(the square root of the flux) is falling with it. Stage C's one-metre hollow "in one build and
none in the next" is that margin. And a surface that follows the bed point by point reads the far
side of any hollow as an adverse *surface*, where a glacier's surface does not follow its bed:
it is smooth over several ice thicknesses, the ice flows down that surface, and it goes on
wearing a bed that rises under it. That is the missing piece, and the published limit above is
what bounds it.

**The rule, as designed** (closures marked: each is this solver's until someone reads the
source that would replace it):

1. **The slope the ice's erosion reads is the ice surface's over a coupling length**, not to
   the next point, **on a glacier's own line** (a point beside the line keeps the step to its
   receiver: [what a first attempt measured](#what-a-first-attempt-at-the-basins-measured)):
   from a point p, walk down the glacier's line a distance L = `coupling` × the
   ice's thickness at p to a point q; the surface slope is (b_p + h_p − b_q − h_q) / D, D the
   distance walked. That a glacier's flow answers to its thickness and surface slope averaged
   along its length is Kamb and Echelmeyer 1986 (*J. Glaciol.* 32(111):267–284; **read**
   2026-12-24, the first 100,000 characters of the publisher's page, abstract and sections 3 and 5,
   © International Glaciological Society): the coupling length ℓ is "one
   to three times the ice thickness for valley glaciers and four to ten times for ice sheets",
   and the weighting is well approximated by "a symmetrical triangular averaging window of
   length 4ℓ". So `coupling` is ℓ over the thickness, 2 by default (the middle of their range),
   and the window is 4ℓ, eight thicknesses, about the point. **The closure**: their window is
   symmetric and triangular, and the form below reads only its downstream half, 2ℓ, as one
   difference, because a sweep's point may read lower levels of the network and not higher
   ones; the upstream half would be read from the last step's ground. Which of the two the
   basins need is for the pass that builds them to measure.
2. **Implicit, like every other term**: the ice's term draws the bed toward the level at which
   that surface would be flat, T = b_q + h_q − h_p, at its own rate F_g = K_g Δt √(effective
   flux) over D in cells; the meltwater's term stays the rivers' law to the receiver's bed b_r.
   One division: z = (z + F_g T + F_w b_r) / (1 + F_g + F_w), with q's and r's heights the
   sweep's iterates (both are lower levels of the network, so a level still reads only levels
   below it and the bytes do not depend on the workers).
3. **The depth is bounded by the published limit, not a clamp**: the ice's term stops where the
   bed's adverse slope to its receiver reaches c times the surface slope, c = 1.5 (inside the
   1.2 to 1.7 above). That is a closed form too: (b_r − b_p) / d ≤ c (b_p + h_p − s_q) / D
   gives b_p ≥ (D b_r + c d (s_q − h_p)) / (D + c d), a mean of the receiver's bed and the
   flat-surface level, and the ice's target is the higher of T and that. A basin is then as
   deep as the surface's fall over a coupling length allows and no deeper, and its far side
   rises no steeper than 1.5 times the ice's surface falls.
4. **Where it digs follows from the flux**, with nothing added: below a confluence, where the
   flux jumps and the surface slope does not; under the equilibrium line, where the flux peaks
   (Anderson's divot); and at a valley's head when the line stands high enough that the glacier
   ends a little below it, which is a cirque (below).
5. **The cost** is one walk of a few points down the line for each point of ice, in the ice
   steps only, and one more place beside each point of the sweep.

**What fills them is already there.** Once the ice has gone the flood finds the basin
(`fill`), the rivers' load builds a delta from its head and levels its floor
([deposition](../subsystems/landform.md#deposition)), and a trough then reads, down valley, as a
rock step, a lake or a level flat, and a rock bar. The rock floor under the fill is the height
less `sediment` today. What the field file should gain when the basins stand is the flat's
extent as a field of its own (the sediment that settled in standing water, kept the way `till`
is), so a solver can tell a lake's fill from a fan on it.

**Cirques, as designed.** No rule of their own is proposed: with the rule above, a glacier that
ends a little below its valley's head (a high line: a cirque glaciation) has its flux peak and
fall within a kilometre, digs its divot there, and leaves a floor below a lip where its snout
stood, with a tarn in `fill`. The headwall is the slope limiter's, at the critical slope of its
rock above the ice. What that leaves out is the headwall's own retreat by frost at the ice's
edge (MacGregor et al. 2009, not read), and the published check on the floor's height against
the equilibrium line (Rea 2009's balance ratios, not opened): a cirque built this way has to be
measured against both before the page calls it one. It needs the sketch to give the ice a
history (a list of stands, each a year and a line's height), which a moraine needs too.

**Moraines as ridges, as designed.** Today what the ice carries is laid where the ice melts,
spread over the glacier's width: a sheet. The rule proposed: **what melts out at a point of the
glacier's line is laid on the ice's margin within half the glacier's width of it** (the iced
points with a neighbour that is not), still in proportion to the melt and still no higher than
the ice is thick. In the ablation zone the margin within reach is the swath's two edges, so the
load makes laterals, which begin at the equilibrium line because nothing melts above it (that
lateral moraines mark the line is the premise of the published "maximum elevation of lateral
moraines" method, known here from a search extract of Hawkins 1985: **secondary**); at the
snout the edges close and the rest of the load makes the arc across the valley. A ridge's height
is then the volume delivered while the snout stood there over the margin's length, and a stand
that lasts builds a taller one; a later, higher stand leaves a recessional ridge up valley, and
the valley behind a ridge holds a lake by the flood's rule with no rule added. The tests it owes:
a ridge across the valley at each stand, standing above the ground up valley of it; the till's
volume equal to what the ice delivered less what the meltwater took; and laterals that begin at
the line.

### What a first attempt at the basins measured

The rule above was built once, on 2026-11-11, measured for half an hour, and **taken out again
whole**: it is not in the tree, and no pin moved. What the attempt found is what the next pass
should start from, in this order:

1. **The held edge comes first.** In the trough test (a trunk falling at 0.02 whose ice leaves
   through the held east edge) stage C's trunk ends at 1,041 m against an edge held at
   1,273 m, and its bed is below its outlet's level for its whole length. The held point on
   the line carries the glacier's 220 m of ice; the held points beside it carry 57 to 111 m,
   their own threads'; the swath's points that drain to those are worn below the edge by the
   difference, and the trench runs up the trunk from there. The ice's surface would have to
   climb 230 m in one point for that bed to be a glacier's. **Stage C's trough numbers (b = 2.2,
   1.7 times as wide, 196 m below the river's bed) are this trench.** Letting a held point under
   a swath carry the swath's ice grades the trunk to its outlet on the axis (37 m below the
   river's bed, 1.26 times as wide, b = 1.45) and leaves trenches of 50 to 200 m off the axis
   near the edge, whose cause was not found; it was not kept. With nothing laid down
   (`deposition` 0) the valley of the snout test ends 68 to 108 m below its base level beside
   the held edge under either rule, so a run with deposition hides the same defect under fill.
2. **The coupling is for a glacier's own line, not for its swath.** Read by every point of the
   swath, the slope over a reach takes the trough's section away (b from 2.2 to 1.47, the width
   a hundred metres up from 59 points to 32): a point beside the line has its receiver toward
   the line, the reach then runs down the valley, and the cross fall that Hergarten's swath
   wears away is divided by the reach's length. Read only where a point's own flux is the
   swath's (its line), with the step to the receiver kept beside it, the section and the
   hanging tributary stay (b = 1.59, a step of 39.9 m) while the edge's trench is still there
   to flatter them.
3. **A basin has to be told from a pond among till.** With deposition on, the snout valley's
   floor is till in mounds up to 92 m thick (the melt-out rule caps till at the ice's
   thickness and no lower), the glacier's line leaves the valley's axis among them, and the
   standing water counted after the ice is mostly behind till. The test that holds a rock
   basin should run with nothing laid down, or flood the rock's surface (the height less
   `sediment`); the one that holds the fill comes after.
4. **What the rule did where it could be read**: with nothing laid down and the line at
   1,400 m the valley held 508 points of standing water where the last ice stood, to 82 m,
   against 386 and 62 m reading the slope to the next point; the one point of the axis whose
   bed rose under the ice stood at 1.28 times the surface's slope, inside the 1.5. Both
   numbers include the edge's trench, so neither is evidence yet.
5. **The limit as built**: T′ = T + (b_r − T) D / (D + c d) wherever the receiver's bed stands
   above the flat-surface level T, in the sweep, one multiply and one add a point under ice;
   and the ice's power over the reach's length in spacings, so a uniform valley erodes as
   before. The sketch gained `ice.coupling` (2) and `ice.adverse_slope` (1.5).

### The two checks stage C restated, and what was found

- **The dammed valley's "level across within 8 m"** is kept as written and run for what it was
  written for (one thread, no banks: 7.6 m). What stage C measured as 12.9 m with its defaults
  is not a floor that is less level: it is the foot of the side slopes' aprons, which the bank
  rule cuts back to a scarp (the tallest step beside the river's own floor is 9.1 m with banks
  and 4.9 m without), on ground the test raises 30 m in its hundred thousand years while the
  river holds its grade to the dam. **The bank rule bounds no such scarp**: a bank of fill falls
  when the water's reach of it is worn, however tall it stands. So the second case holds what
  the rule does give (the river's own floor, the points within the water's depth of its bed, is
  wider than a thread and no narrower than with no bank taken; the step beside it is taller
  than with none) and bounds the scarp by the only thing that does, the uplift over the run.
  That bound is loose (30 m), and looser than stage C's "a quarter of the 87 m", which nothing
  derived.
- **The fan's "under a metre 1,700 m aside"** asked for a plain "as it was", and the plain there
  never was: by the shares (half straight on and a quarter to each diagonal down a plane) the
  water of the mouths facing the line spreads two points either way in the eight rows to it,
  and the far points stand sixteen beyond the massif's edge, so none of it arrives; what does
  is the massif's east and west flanks' rivers, which cross the plain beside it and turn
  south. The deposit along the line runs from 10.6 m opposite the massif to 1.0 m at the
  region's edges, 2.4 and 3.0 m at the far points. The bound is now what an even sheet of the
  same load along the line would stand at (5.5 m): the far points under it, the crown over it,
  since a point lays down G times the load a unit of its water carries and the far points'
  water has run farther over the plain, laying down and gathering clear water. Stage C's "under
  half the crown" was not derived either.

## Stage E (W126): the held edge mended, and the trough measured again

2026-11-11, the afternoon. Stage D left a defect found and not mended, a test that passed
through it, and a design. Stage E counted the defect, mended it at its cause, and measured the
trough again on the mended ice.

### The held edge, counted and mended

**The count** (the trough test's valley, each of its twenty ice steps: the points whose base
level the ice lowers by a metre or more, which is to say the points that read the ice as
thinning toward their receiver, sorted by why):

| Kind | Stage C, first step | Stage C, last step | With stage D's one-line mend, last step |
|---|---|---|---|
| A point of a swath beside its line whose receiver is a held point | 92 points, 113 m in the mean, 319 m at the worst | 78, 59 m, 159 m | 40, 29 m, 230 m |
| A point of a swath beside its line whose receiver is under less of the glacier (it drains out of the swath) | 112, 11 m, 70 m | 215, 13 m, 193 m | 240, 11 m, 57 m |
| A point of a line whose own ice thins | none | none | none |

Every point of this valley makes ice (the line is under its floor), so the ice thickens all the
way down and the third row is the only one the model means. **Both of the others are one
thing: a glacier's ice on a point that does not drain to the glacier's line.** Stage C stamped
a disc about each point of a line and gave the disc the line's ice, so the disc reached points
whose water and ice go elsewhere: at the region's edge, the points that drain straight out to
the held points beside the trunk's outlet; inside, the points at a disc's rim whose receiver
is one step outside it. Each of those has a receiver under some thinner thread's ice and reads
the difference as a snout. Stage D's mend gave the held points under a disc the disc's ice,
which moved the snout to the two held points just outside the last disc's rim: the trenches
"50 to 200 m deep off the axis", which ran up the swath's two margins from there (the bed at
the margin 914 m and 1,029 m, twenty points up from the edge, beside a floor at 1,271 m).

**The published swath has no such points.** Hergarten 2021, section 3, **read** again for
this (the publisher's text through the same fetch): "Let u be any donor of c0 ... The point u
is added to the swath and assigned to c0 if the distance between u and ci is not greater
than" half the width at ci "for any i ≥ 0 ... the same procedure is applied to all donors of
these points ... the largest value of A_i (resulting from different starting points c0) is
taken for each point." A swath is grown from a point of the line **through its donors**. He
does not say which distance (taken here as the straight one, in whole points, as stage C's
radius was), and he gives no boundary condition for the ice at a domain's edge (his example's
east and west edges are periodic).

**The mend**:

1. **A swath is the points that drain to its line.** Each point walks down its own line (96
   points at most, and no farther than the widest glacier's half width from where it started);
   a line point q stands for every line point between the receiver and q once the point is
   within half of q's width of q and its bed is not above q's ice (stage C's clip, kept);
   the point takes the largest flux among those.
2. **And never more than its receiver has.** That is the quoted recursion's consequence (a
   swath is entered through its own points), taken as a cap rather than by keeping every
   swath's membership: a point's swath flux is at most its receiver's unless its own flux is
   the larger. So a step down in the ice from a point to its receiver happens only where a
   line's own flux falls, which is melt. **This solver's closure**: the cap admits a line
   point whose own swath the receiver is not in when the receiver is in a larger one.
3. **A held point carries the thickest ice of the points that drain to it.** It is outside
   the model (no flux is counted there), so this is a boundary condition, and the one that
   adds nothing: the ice goes on as it came. **This solver's**; the paper has none.
4. **The step the ice comes finds the ice twice.** A glacier pays for its melt over the swath
   it had the step before; with none yet, the first step's glacier melted along its line alone
   and ran to the region's edge whatever the line's height (every line of the one-valley case
   reached column 159 of 160 on its first step and 82 to 155 on its second). That was a
   second way to bring ice to an edge it should not reach, found while a test wanted a snout
   that stays inside its region.

**What it measures**: the count's first two rows are empty at every step. In the trough test
no point stands under the edge's height (stage C: 2,407, the lowest by 274 m), the trunk's
axis falls to the edge without a step (1,400 m at its head, 1,290 m at the junction, 1,273 m
for its last kilometre and a half, the edge at 1,273 m), and the ice is 322 m on the last
point inside and on the edge. With the hillslope creep off these hold to the millimetre; with
it on, closed hollows of 9 to 14 cm stand on the floor, which is creep raising a level floor
unevenly where nothing is laid down, and not the ice.

**What it changes that was not asked for**: with less ice put where it does not belong, the
ice's surface is lower, less snow becomes ice, and glaciers are shorter and thinner than stage
C's. The one-valley case with the line at 1,600 m holds ice 32 m thick at the end where stage
C's reached 92 m; its valley glacier is gone from the floor by 65,000 years because the ground
has worn down under the line. And **a tributary's hanging step is 9 m where stage C measured
40 m** (30 m with the swath mended and before the first step was): the step stands where the
tributary's own ice meets the trunk's swath, and that margin moves by a point when the
trunk's thickness crosses a whole point of half width, after which the old step is inside the
swath and is worn away in a step or two. Nothing in the model sets a hanging step's height
from below; the page no longer claims one.

### The trough's section on the mended ice

| What | Statement | Source |
|---|---|---|
| The form and its range | y = a x^b "best" describes a glacial valley's cross-section; b from 1.5 to 2.0; b rises with the intensity of glacial erosion (deeper, narrower sections) | Graf 1970, *Arctic and Alpine Research* 2(4):303–312. **Abstract** (the author's repository record, read again 2026-12-24), where stage D had a search extract. The body was refused |
| A wider range | b between 1.0 and 2.0 "in practice" (Hirano and Aniya 1988); in the Tian Shan 1.03 to 3.50 over 48 sections, with most between 1.3 and 2.5 (Li, Liu and Cui 2001) | The first a search extract, and it pins nothing. The second is **second-hand**: Seddik et al. 2009 (next row), **read** 2026-12-24, in their comparison with field data; Li, Liu and Cui's paper as cited there, not opened. It pins nothing either: the ice test's upper bound of 2.5 is the range in that paper's own abstract ([below](#the-fall-across-a-swath-the-sources-and-the-rule)) |
| What makes the section | A model in which "the erosion rate varies quadratically with sliding speed" forms U-shaped valleys "within 50 ka"; it "primarily simulates the formation of glacial valleys by deepening", where observed valleys "have formed mainly by widening" | Seddik, Greve, Sugiyama and Naruse 2009 (arXiv:0901.1177). **Read** 2026-12-24 (its text): its own sections come to b 1.13 to 2.05. Harbor 1992 (*GSA Bull.* 104:1364), the model it follows, was looked for again and **not read**: the copies found are scans |

**The measure**, as stage D left it: a section's width half way up its lowest hundred metres
over its width at the hundred is (1/2)^(1/b). On the mended ice, the trough test's trunk at
five sections and five ages (the river's b beside it; widths in points of 50 m at the hundred
metres):

| Years of ice | b at columns 40, 52 (above the tributary) | b at 84, 96, 108 (below it) | Width at 96, ice against river |
|---|---|---|---|
| 10,000 | 1.9, 0.8 | 1.7, 1.5, 1.5 | 16 against 9 |
| 20,000 | 2.0, 1.7 | 2.2, 2.3, 1.7 | 23 against 8 |
| 40,000 | 4.3, 6.9 | 5.7, 4.3, 9.4 | 27 against 9 |
| 60,000 | 2.7, 5.0 | 4.5, 3.2, 6.8 | 31 against 11 |
| 100,000 | 3.1, 4.7 | 3.3, 6.4, 4.8 | 39 against 13 |

(The river's b is 0.85 to 1.5 throughout, 1.2 in the mean. The measure is a ratio of two
widths and is ill-conditioned past b = 3, where the two differ by a point or two.)

**So the mended ice does make a trough, and the answer to stage D's question is yes with a
limit.** A glacier's valley passes through the published range in its first 20,000 years
(b 1.5 to 2.3, twice the river's width) and then goes past it to a floor between walls
(b 3 and more). The section at 40,000 years, across the trunk above the tributary, in metres
every 100 m: 1,556, 1,489, 1,411 | 1,360, 1,351, 1,346, 1,342, **1,337**, 1,341, 1,346,
1,349, 1,353 | 1,400, 1,478, 1,558. The floor between the bars is the swath (the ice 250 m
thick over all of it): 23 m of cross fall over 400 m, a slope of 0.06 where the walls stand at
1.5. **Why**: every point of a swath has the line's flux in its stream power (to the 3/4)
and is worn toward its receiver, which is toward the line, so the swath's cross fall is
ground down to a few times the line's own fall; and outside the swath a slope's thinner ice
meets the trunk's at a step in the ice's surface, so the wall hangs above the floor by that
step and is steepened to its critical slope. That is the U of Hergarten's sentence,
"introduced by the swath construction rather than predicted". Once the trunk nears its base
level (the test's does after 40,000 years: the ice wears 2 mm a year) the floor is level.

**What is missing, said plainly**: nothing in the model makes the erosion fall off across a
glacier's width. The published section models (Harbor's, and Seddik's above) wear the bed in
proportion to the sliding speed squared, which is greatest under the thickest ice and falls
to nothing at the margin, and that is what holds a parabola while the valley deepens. A
closure that would do it inside this form is to weigh a swath point's power by the ice over
it under a level surface (the line's surface less the point's bed) against the line's
thickness. It is not built: the rock floor being too level is not what a person objects to in
the pictures (they show level floors, of fill), and the basins come first. The test holds the
published lower bound (b at 1.5 or more against the river's under 1.5), that the section a
hundred metres up is at least the swath wide (which is the model's own statement), and no
upper bound.

**The checks this restated** (each was stage C's number, taken on the trench): the trunk's
bed at the junction "50 m or more below the river's" is now "below the river's and not below
the edge" (25 m: the ice's erodibility is twice the rivers' on a flux the swath shares, and
the edge is 17 m below the junction); "the tributary's steepest step over five times the
river's" is now "taller than the river's, and where the ice thickens by 50 m or more"
(8.9 m against 2.7 m, at the swath's margin, the ice 224 m above it and 294 m below).

### The basins, as built, and what they are worth

Stage D's rule is in the solver, with one thing added that its design did not have and its
first attempt did not find.

**What was built** is the design above, point for point: on a glacier's own line the ice's
term reads its surface from the point to the point twice `coupling` thicknesses down the line
(`coupling` 2, the middle of Kamb and Echelmeyer's one to three; one walk of at most 64 points
for each point of ice, in the ice steps only), draws the bed toward the flat-surface level
T = b_q + h_q − h_p with its power over the reach's length, and stops at the adverse-slope
limit as the closed form T′ = T + (b_r − T) D / (D + c d), c = `adverse_slope` 1.5. A point of
a swath beside the line reads the step to its receiver, as before.

**What the design got wrong: the meltwater's term fills.** The design's update is
z = (z + F_g T + F_w b_r) / (1 + F_g + F_w), the ice toward its level and the water toward
the receiver's bed. Where the ice's level is below the receiver's bed, the water's term in
that formula is positive: it raises the bed toward the receiver, which is deposition by an
erosion law. So a basin came out as deep as the ice's share F_g / (F_g + F_w) of what the ice
alone would dig, and **reading the slope over a reach divides the ice's power by the reach's
length, eight points or so, and its share with it**. Measured in the firn valley (below) with
nothing laid down: with the design's update the valley held 71 points of standing water to
3.5 m, where reading the slope to the next point held 408 points to 13 m; the coupling dug
less than the rule it replaced. In a glacier's lower reach the meltwater is the whole
catchment's and its term is the larger of the two. **The mend**: where the joint update ends
below the receiver's bed, the water's term is left out and the ice works alone, with its own
part of the power, toward T′ (two evaluations of the same formula for such a point, and one
for every other). **This solver's closure**; that subglacial water climbs an adverse bed
rather than grading it is the premise of the published limit itself (it is the water that
supercools on the climb).

**The test valley.** A glacier fed from steep walls does not last: the walls' own ice wears
them 3 mm a year at the default erodibility, they sink under the line, and the one-valley
case's glacier is gone from its floor in 40,000 to 65,000 years. So the basins' valley has a
firn plateau above it (four kilometres falling at 0.025 from 2,000 m, then six kilometres of
valley at 0.03 between sides at 0.5, the line at 1,750 m). The plateau wears down too (its
axis stands at 1,740 m at the head and under 1,440 m half a kilometre in by the end), and the
glacier fills the valley to its edge for about 30,000 years and then draws back up it, so
every reach of the floor has stood under a snout.
That is a retreating glacier, not a steady one; no steady one was found in a hundred thousand
years of this solver's ice.

**What it measures**, nothing laid down and the creep off (so a hollow is rock):

| Run | Points holding a metre of water | Deepest |
|---|---|---|
| The valley under its rivers alone | 0 | 0 |
| Under ice, as built (`coupling` 2, limit 1.5) | 130, columns 132 to 197 of 200, all on the floor | 7.5 m |
| The limit at 0.5 | | 2.4 m |
| The limit at 6 | | 12.2 m |
| The slope read to the next point (`coupling` 0), water not filling | 505 | 34 m |

No point holds more water than the thickest ice that ever stood on it, and none holds any
where no ice stood. The axis' bed first rises after three steps, at five points, the steepest
at 0.89 of the ice surface's slope over its reach (0.26 with the limit at 0.5).

**Reading the slope to the next point digs a pit under every snout.** With `coupling` 0 the
only thing that lets a bed fall below its receiver is the ice thinning from one point to the
next, and this model's ice thins fastest at its snout (its thickness goes with the flux to
the power 0.3, and a glacier pays its swath's melt along its line, so the last half
kilometre loses about five metres of ice a point). So each step's snout leaves a pit a few
points long and up to 34 m deep, and a retreating glacier leaves a row of them, a saw-tooth
down the valley's axis (the bed at 1,312, 1,320, 1,314, 1,308, 1,302, 1,313, 1,309, 1,307,
1,303, 1,310 m every 250 m). Read over a reach of four thicknesses the same thinning is spread along the reach
and the pits become one long shallow basin. That, and not a deeper basin, is what the
coupling buys.

**What they are worth in a sketch, said plainly: little yet.** The basins are dug in the
glacier's lower reach, and that is where the till rule lays what the ice carries, to no more
than the ice's thickness. With deposition on, the firn valley when its ice leaves holds 819
points of water to 40 m, most of it ponded behind till and not in rock (stage D's solver:
287 points to 75 m), and 40,000 years of rivers fill all of it. The two-range sketch
(512 by 512 at 32 m) holds one point of a metre of water after its ice age with stage D's
solver and none with this, and with a colder ice age that ends one step before the run does
(the line at 600 m) it holds 11, where stage D's holds 2. **The pictures still show no trough lake.** What stands
between the rule and a lake a person can see is the till: laid as moraines on the ice's
margin (stage D's design, not built) it would dam the valley at the snout and leave the basin
open behind it, which is the order the photographs show: bar or moraine, lake, flat.

**Not built, and the state of each**:

- **The fields.** The rock floor under a basin's fill is the height less `sediment`, as it
  was; the flat's extent (the sediment that settled in standing water, kept apart the way
  `till` is) is not a field, and the field file is unchanged at version 3. To add it: the two
  places the books lay sediment in a lake (`spread` at a river's mouth and `fill_lake` on the
  floor) add to an array beside `till`, capped by the sediment each step as till is.
- **Cirques.** The rule is the basins' under a glacier that ends near its head; the sketch's
  ice needs a history of stands (years and line heights) to hold a glacier there, and the
  one-valley case shows why a single stand will not: the glacier is never still.
- **Moraines as ridges**, and till capped below the ice's thickness: the first thing to
  build, for the reason above. Stage E measured till to 58 m under ice 36 m thick at the last
  step (the cap is the thickness of the glacier that laid it, and earlier glaciers were
  thicker).
- **The section's fall across a swath** ([the trough's section](#the-troughs-section-on-the-mended-ice)).
- **A hanging valley worth the name**: a test valley whose tributary is much thinner than
  its trunk.

**What the solve costs.** The ice's new work is inside the ice steps: one walk down each
point's line for its swath (which replaced the stamp of a disc about every line point), one
more for its reach, and for a point whose joint update ends under its receiver's bed a
second evaluation of the update. The two-range sketch (512 by 512, 300 steps of which 76 are
ice), `engine-content landform --jobs 5` in `msvc-release`, the base's executable and this
one's run alternately on a machine at 76% to 84% CPU before each run: the subsystem page's
[performance notes](../subsystems/landform.md#performance-notes) had the pairs, and
they are here since stage F:

**Stage E, the ice's swath by a walk and the basins' rule** (W126, 2026-11-11). The same
two-range sketch (512 by 512 at 32 m, 300 steps, 76 of them ice), `engine-content landform
--jobs 5` in `msvc-release`, the base's executable (b8eb339a, built in the same tree and
copied out) and this one's run alternately, the machine at 76% to 100% CPU before each run
(eleven other agents building), so every figure is an upper bound:

| Pair | Base | This solver | |
|---|---|---|---|
| after the swath's mend alone | 106.3 s, 89.6 s | 103.3 s, 111.5 s | |
| with the basins' rule | 106.9 s, 92.0 s | 114.4 s, 107.0 s | the sweeps 51.6 and 45.1 s against 54.9 and 49.8 s; the network 18.8 and 16.1 s against 19.8 and 18.5 s; the flood, **whose code did not change**, 16.4 and 14.0 s against 18.6 and 18.6 s |

So nothing is measured beyond the load: the part that did not change moved by more than the
parts that did. What the ice's new work is, in the ice steps only: a walk of at most 96
points down each point's line for its swath (in place of a disc stamped about every point
of a line), a walk of at most 64 for its reach, and a second evaluation of the update for a
point whose joint update ends under its receiver's bed. The solve holds 20 more bytes a
point while it runs when the sketch has ice (a line's own thickness, the reach's far point
and its length), and four arrays of the network (28 bytes a point) in place of one (8).

## Stage F (W127): what the ice leaves

2026-11-11, the night. Stage E left basins that a sheet of till buried. Stage F replaces the
till rule with what is published of where a glacier's load goes: a ridge at the snout, a thin
sheet under the ice, and the rest to the meltwater; gives the sketch's ice a history of stands;
and writes the fields the next solvers read. **The reading was through a fetch that answers
questions of a page**, so a quotation below is the text that reading returned, not a line
checked against the page; where only an abstract or a search extract was reached it says so.

### Moraines and lodged till: the sources

| What | Statement | Source |
|---|---|---|
| A moraine's volume is a flux times a time | The lateral ridges of one glacier hold about 9,060,000 m³, an average increment of 1,160 m³ a year, built "largely during the past 5 000 years" from the retreat of 1.55 km² of rockwall at about a millimetre a year | Small 1983, *J. Glaciol.* 29(102):250–259 (Glacier de Tsidjiore Nouve). **Read** (the publisher's full text, once, through the fetch). The balance is his: volume = supply × duration |
| How tall a ridge is | Lateral embankments "up to 60 m in height on their distal flanks"; abandoned dump moraines "standing characteristically 100 m or more above the present glacier"; ice-cored ridges "up to 10 m or more" | The same, **read**. `moraine_height_m` 60 is the tallest *ridge* in it (the 100 m is a ridge's crest above a glacier that has since thinned, not a ridge's height) |
| A ridge's flanks | Distal slopes of the main ridge 31 to 41 degrees; the embankment's distal face about 40; proximal faces of abandoned ridges 70 or more | The same, **read** (as the fetch paraphrased the figures). `k_moraine_flank` 0.6 is tan 31°, the gentlest, and under the sketch's critical slope (0.8 by default), so the limiter leaves a ridge as laid. The steep ice-contact face is not modelled |
| Relief of moraines in general, and what sets a volume | Some ice-marginal moraines "show relief of hundreds of metres"; volume "depends on ice velocity, the volume of debris within/upon a glacier, and the duration of ice margin stability" | Barr and Lovell 2014, *Geomorphology* 226:44–64. **Secondary** (a search extract; the full text would not open). No scaling of height with glacier size was found in anything reached, and none is used: the cap is a measured height and the glacier's own thickness |
| The load leaves at the terminus | "Simulated glaciers advance to steady states in which ice accumulation equals ice ablation, and debris input equals debris loss from the glacier terminus" | Anderson and Anderson 2016, *The Cryosphere* 10:1105. **Abstract only** (the PDF would not decode; its section on deposition was not read). This is why the ice's share is laid at the snout and not along the melt, where stage E laid it |
| The ice's share of a glacier's load | Ice-borne debris flux "ranges from 10^5 to 10^6 m3 a−1", "one to two orders of magnitude lower than the glacifluvial sediment fluxes"; the meltwater "constitutes 83.6–98.6% of total sediment yields" | Hunter, Powell and Lawson 1996, *J. Glaciol.* 42(140):123–135 (three Alaskan tidewater glaciers). **Read** (the publisher's reader, through the fetch, which warned its text layer is poor). `carried` 0.1 is inside the 0.014 to 0.164 that leaves for the ice. They are tidewater glaciers; no figure for a land-terminating valley glacier was reached |
| That meltwater carries most of it | At temperate glaciers channelled water under the ice is widely held to move more sediment than anything else does | Swift, Tallentire, Farinotti, Cook, Higson and Bryant 2021, "The hydrology of glacier-bed overdeepenings", *Earth Surf. Process. Landforms* 46(11), doi:10.1002/esp.5173, introduction and discussion, citing Alley et al. 1997 (*Quat. Sci. Rev.* 16:1017) and Herman et al. 2011. **Read** 2026-12-23 (the publisher's version in the authors' repository; CC BY-NC-ND). It states the view and measures no share; Alley et al. was not opened |
| How thick the till under a glacier is | A penetrometer through boreholes under about 100 m of ice went "between 0.2 and 0.35 m"; "the mean maximum penetration was ∼0.3 m", with the authors' caution that they could not tell till that ends from till that stiffens, a stone or the bed | Hooke, Hanson, Iverson, Jansson and Fischer 1997, *J. Glaciol.* 43(143):172–179 (Storglaciären). **Read** (the first 100,000 characters). Hooke and Pohjola 1994, *J. Glaciol.* 40(134):140–148, introduction, **read** 2026-12-24 (© International Glaciological Society), put a discontinuous till of 0.2 to 0.5 m through the same glacier's overdeepening, from resistivity, seismic and borehole work |
| How fast a glacier wears its bed | About 0.01 mm a year under polar and thin plateau glaciers to about 0.1 under temperate valley glaciers (the upper end of the review was not reached); 0.24 mm a year at Tsidjiore Nouve | Hallet, Hunter and Bogen 1996, *Global Planet. Change* 12:213–235, **secondary** (a search extract); Small 1983, **read** |

Not reached, so nobody looks in the same places: Benn and Evans's textbook; Kirkbride and
Winkler 2012; Putkonen and O'Neal 2006 beyond one line (a moraine's crest lowers by a quarter
of its final height); Evans et al. 2006 on subglacial till; Vacco, Alley and Pollard 2009 and
2010 beyond their abstracts (a flowline model that lays moraines from a sediment flux: "the
number, positions, and volume of moraines formed all are sensitive to the climate history").

### The rule, and what in it is this solver's

**The balance.** A ridge's volume is the ice's delivery to the snout over the time the snout
stays: each step, at a point ice reaches and none leaves, `carried` of the sediment arriving is
the ice's load, and the ridge takes it up to its cap. The rest, the water's nine tenths and
what the cap refuses, goes on down the river. Checked against Small's ridge: the stand
valley's ice (a plateau of 10 km²) brings 114,000,000 m³ to its snouts in 30,000 years,
3,800 m³ a year, where his ridges grew by 1,160 m³ a year below 1.55 km² of rockwall. That
is the ice's tenth; the whole load at the snout is ten times it, some 3 mm a year off the
glacier's bed, and **the model's ice wears its bed ten to thirty times as fast as a
measured valley glacier** (0.1 to 0.24 mm a year), which the subsystem page already says
("the ice is fast"). So a 5,000-year step's delivery overfills a ridge at the cap (a 60 m
ridge 500 m long holds about 5,000,000 m³; a step brings 19,000,000 m³), and **what sets a
ridge's size here is the cap, not the balance**: every step's snout gets a ridge up to its
cap (the lesser of 60 m and the glacier's thickness; the tallest standing in that valley is
24 m), and of the 114,000,000 m³ delivered 11,000,000 m³ was laid as ridges. With an
erodibility that gave measured rates the balance would bind, and a stand of several steps
would be what builds a tall ridge.

**The shape** (this solver's): across the valley square to the way the line runs for the
next half width; as long as the glacier's width at its widest (the largest flux up the line:
a snout is a lobe, where this model's width, which goes with the local flux, ends in a
point); stopped by the first ground above the highest crest there could be; the crest one
level for three quarters of a spacing either side of its line (so the points between two
points of a diagonal crest are crest too); flanks at 0.6; a point's ridge never more than
the cap. The level is found by forty halvings of sums and comparisons.

**The gate** (this solver's, and what the first attempt lacked). Built first as a ridge
across the line, the rule sent the stand valley's snout from column 159 to the region's edge
on the second step and again on the fifth (159, 199, 170, 134, 199 against 159, 142, 140,
127, 115 with nothing carried). The count: a ridge dams the valley, the flood fills the
hollow behind it, and on a filled flat the receivers are a fan toward the spill, so the
tongue's points beside its line no longer drain to it; the swath, which stage E defined as
the points that drain to the line, loses them; and a glacier pays its melt over its swath.
A terminal moraine is not closed while it is built (its glacier's river leaves through it),
so the river's points take no till: the receiver's path down, the largest donor of water up
(by water and not by ice: a second, smaller glacier may end a point below the first, and its
ridge must not close the first's river), and any point that passes as much water as the
snout does (a larger river its ridge would otherwise cross). With the gate the two runs'
snouts agree to a point at every step. **What that costs: a moraine dams nothing.** A lake
behind one is then held by what the model lays in front of the snout (outwash, by the
rivers' law) and by rock, as the published "glacial series" has it (basin, moraine, outwash
plain), and not by the ridge's crest. **The swath on a filled hollow is the weakness under
this**, and it is still there for a basin the ice digs under its own tongue: Hergarten's
donors-of-the-line definition has the same hole on any flat.

**The lodged sheet** (the thickness is the measurement; the rest is this solver's). A point
under ice keeps up to `lodged` of the ice's thickness of what passes: 0.005, half a metre
under 100 m, the thick end of the Storglaciären layer; one glacier's measurement scaled by
thickness, which nothing read supports or refutes. Laid as ordinary sediment it was wrong
twice, each measured on the trough test's trunk: stripped and lodged again every step it is
loose ground the cut must go through first, so where the ice wears less in a step than the
sheet is thick the rock is never reached (the tributary's hanging step fell from 14 m to
3 m); and taken out of the cut but stripped by the step's books and lodged again, the wear
was cancelled in the books instead (the trunk's bed at the junction stood at 1,315 m, the
river's own level, against 1,290 m). **So the sheet is the ice's sole**: it is no part of
the loose ground in the sweeps, the books take a step's wear from under it, and it is
topped up only by what it lacks. With that the trunk's junction was back at 1,291 m (before
the section's rule below, which moved it again).

**Stands.** `stands` is a list of years and line heights, each after the one before. The
line is constant between them: a glacier's snout is still while its line is, as far as the
ground lets it. It does not let it far: the stand valley's glacier draws back 9 points
(460 m) a step with the line still, because its ice wears its own plateau down 10 m a step
(no steady glacier: stage E's finding, unchanged). So a stand in this model is a row of
ridges up the valley, one a step, not one ridge, and `moraine_crest` marks which stand laid
each.

**Not built: lateral moraines.** A ridge is laid at a snout only. Small's lateral ridges
are built of rockwall debris carried on the ice's margin (four fifths supraglacial); here a
slope above the ice sheds to its rivers, and nothing rides the margin.

### The fall across a swath: the sources and the rule

| What | Statement | Source |
|---|---|---|
| The form | A glacial valley's cross-section "can be described in terms of power law (y=axb) or quadratic equations"; the exponent's range is commonly "1.5–2.5"; the fit is "sensitive to the origin selection" | Li, Liu and Cui 2001, *Geomorphology* 38:153–166. **Abstract** (a mirror of the record), where stage E had a later paper's quotation of 1.03 to 3.50 |
| The developed form | A fully developed glacial valley's section is a catenary, which a parabola (b about 2) approximates; fitted b runs about 1.0 to 2.0; two trends of b against the form ratio, one of deepening and one of widening | Hirano and Aniya 1988, *Earth Surf. Proc. Landf.* 13:707–716. **Not opened** (refused again 2026-12-24): search extracts, which pin nothing; the measure rests on Svensson 1959. Faraoni 2020 (*J. Glaciol.* 66(259):876–879, doi:10.1017/jog.2020.47, **read** that day, CC BY 4.0) says in a footnote that they set their constraint wrongly and that the catenary is not physical |
| How long it takes | "the formation of a steady-state U-shaped valley takes approximately 10^5 years" | Harbor, Hallet and Raymond 1988, *Nature* 333:347–349. **Secondary** (a search extract of the abstract) |
| What makes it | A model in which "the erosion rate varies quadratically with sliding speed" forms U-shaped valleys "within 50 ka" | Seddik et al. 2009 (arXiv:0901.1177), **read** 2026-12-24. Harbor 1992 was looked for a third time and **not read**: the one copy is a scan with no text layer, and no abstract of it was reached. How sliding varies across his section is known here only from a line of a search extract and is not relied on |

Svensson 1959 (read by stage D) and Graf 1970 (abstract, stage E) stand as they were: a
trough's side is a parabola, b 1.5 to 2.0.

**A first closure, measured and taken out.** In the spirit of the section models: beside its
line a glacier's wear goes with the ice over the point under a surface level across the
valley, to the fourth power (the square of a sliding speed that goes with the square of the
stress the depth gives; that sliding law is from memory, not read). The trough test's trunk
then measured b = 6.3 at 100,000 years with its section a hundred metres up 87 points wide
over three sections (stage E: 4.9 and 107): a narrower floor between steeper walls. The
reason is the stream-power form itself: a point is drawn toward its receiver's bed, so once
a trunk stops cutting down every point the ice wears at all is ground to the floor, however
its wear is weighed; a weight only decides how wide the floor is.

**The rule** (this solver's): beside its line a glacier wears nothing that stands outside
its own section, and the section is the published parabola, from the line's bed to the
ice's surface at the swath's margin: a point x off a line whose ice is h thick and whose
half width is X is worn no lower than the line's bed plus h (x / X)². It is a floor under
the level the ice's term draws the point to, in the same update; the meltwater's term is
untouched. **The form is put in, not predicted**, as Hergarten says of his U ("introduced by
the swath construction rather than predicted"): the model takes a glacier's width and
thickness from its flux by rule, and the section between them is the published one. What
the solver adds is when the ground reaches it and what the rivers and the walls do beside it.
**The line abreast of a point** is where the point's walk down its own receivers first meets
the largest glacier on the way: a point with over twice the flux of every point before it
(down one glacier the flux changes by less a point; a slope's own thread of ice is met
first and is not it). A point with half that flux or more is on the line and has no floor:
taken first as "its own flux is under its swath's", the floor fell on the trunk's own line
wherever its flux still grows downstream (its swath's flux is then the larger flux a few
points on), held each line point 2 m above its receiver, and stood the trough test's trunk
47 m too high at the junction.

**The section over time**, the trough test's trunk at five sections and five ages (the
river's b beside it is 0.85 to 1.5 throughout; widths in points of 50 m at the hundred
metres):

| Years of ice | b at columns 40, 52 (above the tributary) | b at 84, 96, 108 (below it) | Width at 96, ice against river |
|---|---|---|---|
| 10,000 | 2.2, 1.0 | 1.9, 1.9, 1.4 | 13 against 9 |
| 20,000 | 1.9, 0.9 | 1.9, 1.6, 1.6 | 14 against 8 |
| 40,000 | 1.9, 0.9 | 1.9, 1.4, 2.2 | 15 against 9 |
| 60,000 | 1.9, 0.7 | 1.6, 2.2, 2.2 | 15 against 11 |
| 100,000 | 1.9, 2.6 | 1.4, 2.2, 2.2 | 15 against 13 |

(Stage E's table for the same sections ran 1.5 to 2.3 for 20,000 years and 3 to 9 after.)
The section across the trunk above the tributary at 100,000 years, in metres every 100 m:
1,669, 1,602, 1,550, 1,470, 1,401, 1,352, 1,329, **1,323**, 1,328, 1,351, 1,400, 1,469,
1,549, 1,579, 1,619: against the parabola through the swath of the 300 m of ice that stood
there for most of the run (8, 33 and 75 m above the line at 100, 200 and 300 m off it) the
bed stands 6, 29 and 78 m up. **The slot**:
the same section at 40,000 years is 1,427, 1,401, 1,379, **1,335**, 1,378, 1,393, 1,427,
its line 43 m under the points 100 m either side where the parabola asks 8 m. While the
trunk cuts down (2 mm a year) its line is worn first and the points beside it are drawn to
a section drawn from the line's bed as the step began, so they follow behind; column 52
reads a V at its line (b 0.7 to 1.0) until the trunk nears its base level, and 2.6 after.
With an ice that wore at measured rates the lag would be a tenth of it.

**A hanging valley, from the same rule.** A tributary's bed inside its trunk's swath is
worn only where it stands above the trunk's section, so the step is where the two meet: in
the test, six points off the trunk's line of twelve, 22 m in one point (stage E: 14 m at the
swath's margin, by how long the margin sat on one lattice point), and no steeper than the
section at its margin, a spacing a point. **Not built**: the tributary's own ice. A
tributary's surface meets its trunk's, so its bed at the margin should stand the trunk's
thickness less its own above the trunk's floor. Lowering the section's level by the point's
own ice does that for a tributary glacier; measured, it also lowered the section 20 to 45 m
across the whole swath (a slope's thread of a few points of flux is that thick by this
model's width rule) and the trough read b = 3.0. It wants a thickness for ice too small to
be a glacier, and a test valley with a thin tributary.
### What the two-range sketch shows, and why no lake lasts

The sketch (512 by 512 at 32 m, 300 steps, ice from 1,100,000 to 1,480,000 years with the
line at 800 m, the run ending at 1,500,000) and three variants of it, this solver in
`msvc-release`, counts over the points ice ever stood on (38,092 of the 262,144 as sketched,
the ice 95.7 m at its thickest ever):

| Run | Moraine of a metre or more | Crest points | Tallest ridge | Water of a metre or more | Lake fill of a metre or more |
|---|---|---|---|---|---|
| As sketched (20,000 years after the ice) | 20 points | 15 | 9.1 m | none (the deepest 0.51 m) | none |
| The same, ended when its ice does | 120 | 78 | 33.9 m | 3 points, to 10.6 m | 2 |
| With stands (the line at 950 m from 1,400,000 and 1,100 m from 1,440,000), as sketched | 8 | 7 | 4.9 m | none (0.27 m) | 1 |
| A colder ice age (the line at 600 m, the ice gone one step before the end) | 319 | 193 | 38.3 m | 2 points, to 1.9 m | 221 |

**The brief's result is not there: no lake stands in the sketch at its ice age as
sketched**, behind a moraine or in a basin, and with stage E's solver none did either. Why,
each measured or counted:

1. **The sketch's ice is thin**: 95.7 m at its thickest ever, on a range 1,150 m high with
   the line at 800 m. The basins' rule digs to what the surface's fall over four thicknesses
   allows, so its basins are a few metres.
2. **A basin is filled as the ice draws back over it.** Nine tenths of a glacier's load
   goes on with its meltwater, into whatever stands in front of the snout, and the model's
   load is ten times a measured glacier's. In the firn valley, 60,000 years of ice leave 35
   points of water to 3.7 m in rock; 40,000 years of rivers leave 8, to 1.4 m, with 411 m
   of fill over a cell among the 35. In the colder sketch the 221 points of lake fill are
   those lakes: flats now.
3. **A sill does not last.** A river cuts a sill at the rate its erodibility and its size
   give: at the sketch's 1.2e-5 a year a river of 10 km² moves a step in its bed some 190 m,
   six points, in a 5,000-year step, and till goes twice as fast. A moraine's gate is at the
   floor to begin with.
4. **Ridges do not last either.** The sketch lets its rivers cut at every point
   (`channel_area_m2` 0) and till is loose ground at twice the rock's erodibility, so a
   ridge's flank at 0.6 loses two to three metres a step: of 120 points of ridge when the
   ice leaves, 20 are left 20,000 years on. Published moraines of that age have lost a
   quarter of their height (Putkonen and O'Neal 2006, one line of an extract).
5. **With stands the last stand has no ice to speak of** (135 points under 12 m of it at a
   line of 1,100 m), and the first stand's ridges are 80,000 years old by the end.

What a later pass needs for a lake a person sees in such a sketch: an ice age that ends at
the run's end or near it; thicker ice (a colder line, or a higher range); and either a
sediment yield that falls when the ice goes or lakes deep enough to outlast it. And the
ridges need a rule for how loose a moraine is (not read: nothing reached gives till's
erodibility against alluvium's).

### Not built in stage F, and the state of each

- **A lake that lasts**, and **a ridge that lasts**: the two findings above. Neither is a
  rule missing from the ice; both are what the rivers do to loose ground and to a sill in
  the steps after. What to read first: what is published on how long moraine-dammed and
  rock-basin lakes last against their catchments' yield, and on a till's erodibility.
- **Lateral moraines**: wants the debris a slope sheds onto a glacier's margin kept on the
  margin (it goes to the rivers today) and laid along it below the line.
- **A tributary's own ice in its hanging step**: the rule is written above; it wants a
  thickness for ice too small to be a glacier, and a test valley with a thin tributary.
- **Cirques**: the basins' rule under a glacier that ends near its head. `stands` can now
  hold a line high enough; no test valley was built for one, and the head's glacier would
  have to stand still, which no glacier of this solver does.
- **A steady glacier**: unchanged from stage E (the ice wears its own accumulation ground
  10 m a step). The section's rule takes some of that wear off the walls: the stand
  valley's snout draws back 9 points a step where it drew back 11, and the one valley's
  thickest ice at the end is 38 m where it was 32 m.
- **The swath on a filled hollow** (the gate's reason): a glacier whose bed holds a hollow
  loses the swath over it, for a basin it dug as for a ridge. The gate avoids making one;
  it does not mend the swath.
- **Moraines as arcs**: a ridge is a straight bar square to the valley. A snout's lobe
  would bow it down the valley.