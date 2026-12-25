# The border of a step between two grass covers, counted (G283, G284)

Written 2026-12-23 as text, built and run 2026-12-25 with MSVC: a case that counts and this page.
Nothing the sward places has changed, and nothing has been drawn: no picture of either fault exists
yet. The counts were first worked by hand from the placement's arithmetic, in a script outside the
repository, and the engine's own, printed by the case, came out the same.

## The two questions

G282 lays a step between two covers as an edge of the denser class over an even patch of the thinner
([a step between two covers](grass-sward.md#a-step-between-two-covers)). It left two faults, both
found by reading and neither seen in a picture:

- **G283, a corner drawn whole.** Where one of a cell's nine painted points is the thinner cover,
  the paint is a corner and the edge's shape is a straight line. The fit is refused, and the cell
  draws the class at its centre evenly.
- **G284, the dense side aside.** The edge has two amplitudes, two thirds and whole. Over a cover of
  42 of 255 the dense side then draws 0.83 or 1.17 of its paint, by the cell's hash.

Both rows ask first how many cells, and whether they show. A new shape in the edge's code is written
only if they do.

## What is counted

`domain/flora/tests/sward_step_border_tests.cpp`, no driver. It expands the walked meadow's own
entry (its seed, its window, its four classes) over a painted field, and reads each uneven cell back
from its placements: laid by an edge, laid by a block, or drawn whole. A cell counts as steep where
its paint spans at least 0.6 of the class, which is where an edge is tried at all. For a laid cell it
takes the densest drawn spot over the densest painted one, and counts a side as aside past 5 %.
Every field is counted twice, with the coded edge (the default) and with `paint_blocks`
([G308](sward-brush-paint.md)).

The fields are G282's disc, the walked meadow's paint, and painted shapes (two discs, a square, a
square turned thirty degrees, a 2 m stroke and a ring) with 0, 42 and 80 of 255 inside them.

Where the hash decides a count (the meadow's blob and trail) the case holds the figure of its first
run. The shapes at 80 turn on it too and are printed, not held. The other counts are the same whatever
the hash, and are held as worked.

A cell whose line does not fit draws at its centre's paint, so one whose centre is painted none
places nothing. The case counts those apart: they are bare ground, not full grass.

## The counts

The engine's columns are the case's own output. The hand-worked ones give the same counts if every
free cell drew the one amplitude, then the other; the engine draws a mixture of the two, cell by
cell.

| Field | Steep cells | Drawn whole | Dense sides low + high | Drawn whole with blocks | By hand, drawn whole at two thirds / whole | By hand, dense sides aside at two thirds / whole |
|---|---|---|---|---|---|---|
| G282's disc | 36 | 12 | 17 + 7 | 0 | 12 / 12 | 24 / 24 |
| The meadow's blob | 36 | 4 | 11 + 15 | 0 | 3 / 17 | 26 / 19 |
| The meadow's trail | 138 | 0 | 39 + 35 | 0 | 13 / 2 | 69 / 73 |
| The field's outline, less the pond's corner | 223 | 0 | 1 + 2 | 0 | 0 / 0 | 3 / 3 |
| Shapes at 0 of 255 | 259 | 0, and one cell bare | 19 + 69 | 0 | 0 / 0, and one cell bare | 88 / 88 |
| Shapes at 42 | 259 | 66 | 113 + 49 | 0 | 66 / 66 | 193 / 139 |
| Shapes at 80 | 259 | 7 | 19 + 3 | 0 | 1 / 163 | 19 / 62 |

By each cell's odds of drawing either amplitude, about five of the blob's 36 cells would be drawn
whole and about two of the trail's 138; this meadow's seed draws four and none. The blob's four stand
at (-14, -10), (-15, -9), (-16, -8) and (-22, -9), each cell named by its least corner in metres, and
draw 0.06 to 0.09 of the class over their paint as a mean over the cell. Its laid cells' dense sides
draw 0.83 to 1.19 of theirs.

What the table says:

- **The walked meadow's blob is not G282's disc.** Three of its cells are refused at either
  amplitude, all at the south-east cut corner, and not twelve.
- **A second cause, which neither row names.** The amplitude is drawn before the fit is tried. A cell
  whose rise is just over two thirds can draw the whole amplitude, whose best line is refused, while
  two thirds would have fitted; a cell just under a whole rise can fail the other way. Fourteen of
  the blob's cells are of this kind. Trying the other amplitude before refusing would lay them, and
  needs no new shape: it is the first thing a second stage of G283 would do.
- **One cell is lost the other way.** At the west corner of the turned square painted at none, three
  points are bare and the centre is one of them: no line fits, and the cell draws nothing where most
  of it is painted full.
- **A side read aside is not always G284's fault.** A line laid across a corner or a narrow strip
  peaks above or below the paint as well: the shapes at 0 of 255, which G284 calls exact, have 88.
- **Blocks leave neither fault.** Every steep cell is laid and no spot is over its paint by 5 %. Where
  a single point is the denser, a block's peak reads up to 13 % low, since its last texel is centred
  6 cm inside the cell's corner. The case prints that and does not hold it.

## The meadow's paint

Two things about the walked meadow's paint came out of reproducing it.

- **Its hard edges are an accident of rounding.** `tools/sward-cook.ps1` means the crown's shade to be
  a soft cone 9 m in radius and the field to thin out over its last 4 m. `[Math]::Max(0, ...)` and
  `[Math]::Clamp(..., 0, 1)`, given whole numbers first, take PowerShell's overloads for whole
  numbers and round the fraction. The cone becomes a disc 4.5 m in radius at 42 of 255, and the ramp
  a step. As meant, the paint would span too little a cell for any edge at the blob. The script is
  left as it is: other measurements stand on this meadow.
- **The image does not line up with the mask.** Its 257 texels are read over 256 half-metre steps, so
  a mask point falls between texels and a hard step picks up a point or two of in-between paint. That
  is what gives the blob's north and west sides their rises of 0.62 to 0.75.

The case's paint is written from the script's arithmetic and the mask's evaluation. Worked in the
same script outside the repository, it equals the cooked mask of the walked meadow at all 16,641
points of the field.

## The pictures that decide

Three offscreen stills from the blob's stand, (-18, 1.7, -2) facing (-18, 0.2, -12), at the owner's
settings and 15 h: the meadow as it is walked, the same with its sward read whole
(`"stream": false` on the placement entry), and that one with `"paint_blocks": true`. The second and
third differ by the one switch. The whole read is needed because a streamed tile's blocks do not
reach the renderer yet, which is a limit of G308's second stage and G308's to lift
([why the switch stays off](sward-brush-paint.md#stage-2-as-built)). Whether a fault reads from the
stand is the owner's to say; the stills are what they are shown.

- **A shape for the border is worth writing** if the first still shows, at the walker's height,
  squares of full grass standing into the blob at its south-east corner, or the dense side of the
  border stepping from cell to cell, and blocks are not to become the default.
- **Both rows close on the blocks** if the first shows either and the third shows neither.
- **Both rows close as not visible** if the first shows neither.

## Not known

- Every picture above.
- Whether GCC and Clang count the same. By hand no cell's fit lay nearer the limit it is refused at
  than 0.0066 of its even share's miss, so a float's last digit should not move one.
- Whether the first picture's border reads differently under a cover other than the short sod.
- What blocks cost on the walked meadow, which is [G308's to measure](sward-brush-paint.md).
