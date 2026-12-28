# The bounce in two passes, and what a dim room's noise is (2026-12-28)

What `renderer.gi.split`, `renderer.gi.hit_read_one` (R562) and `renderer.gi.tile_windows` (R561)
cost and look like together, and whether the wind is what makes a room's bounce restless. All three
are off by default ([renderer](../subsystems/renderer.md), "Indirect light").

**The machine**: an RTX 4070 Laptop (8 GB), driver 621.47, 54 to 67 °C, no other GPU work, `msvc-release`,
offscreen at 1920x1080, `--raster rt --shadows rt --rt-budget-mib 1024`, accumulation on. No test suite,
no other card and no window was run for this page.

## What the pass costs

`gi sample` plus `gi hits`, the mean of 200 frames after 200 of warm-up, two flights a variant in the
order A B C D, D C B A; the two agree within 0.05 ms. *Calm* is `renderer.gi.guide` and
`renderer.gi.memory`, both off by default.

| Scene | One pass | The three settings | One pass, calm | The three, calm |
|---|---|---|---|---|
| grass, trees and water (`pool-under-trees` with sward on its banks) | 6.57 | **2.48** | 6.99 | **2.63** |
| the village's house 0 by day, held inside | 3.93 | **3.00** | 4.45 | **3.29** |

The room gains less. The likely reason, not measured: nearly every ray there hits a wall, so there are
few escaped lanes to give back, and the full read stops early where cells are whole. The rays differ by under 1 %
between the columns (who asks for a young ray changed).

**The lookup's redraws**, the grass scene, calm: up a level at the first empty corner 2.48 ms, no
redraw but the point's own cell 2.44, three redraws 2.63, six 2.76, the full read 3.16.

## The room's brightness under the one probe

The mean displayed level of the pixels at codes 8 to 32, held inside, against the full read's 18.52:
up a level at the first empty corner 19.66, the point's own cell 18.75, one redraw 18.71, three 18.66,
six 18.61. Half the corners round a wall lie off it, where no sample lands; the level above holds
the lit window. Three was taken.

## What the noise is

The village with three apple trees and tall grass set outside the room's window, 120 frames held
inside. Of the pixels at codes 8 to 32: the share of pixel-frames that move a whole code of luma, that
move any channel, and the mean change of light.

| | luma step, % | any channel, % | light, % |
|---|---|---|---|
| one pass, trees swaying | 0.038 | 8.62 | 0.394 |
| one pass, trees held still | 0.038 | 8.62 | 0.394 |
| one pass, wind at three times the strength | 0.038 | 8.62 | 0.394 |
| the three settings | 0.042 | 8.59 | 0.388 |
| one pass, calm | 0.020 | 3.17 | 0.148 |
| the three settings, calm | 0.020 | 3.20 | 0.147 |

**The wind is not it.** The trees do move (pixels in the window differ by up to 79 codes between the
swaying and the still run) and the room's change does not. It is the rays' own chance.

**On walking in** the noise stands as blotches. The spread of the error against the same view settled,
in codes, three frames after the walk stops, over blocks of 1, 4, 16 and 64 pixels (each variant against
its own frame 499, which has noise of its own):

| | 1 | 4 | 16 | 64 |
|---|---|---|---|---|
| one pass | 0.94 | 0.78 | 0.49 | 0.26 |
| the three settings | 0.93 | 0.77 | 0.48 | 0.24 |
| one pass, calm | 0.51 | 0.36 | 0.25 | 0.19 |
| the three settings, calm | 0.50 | 0.34 | 0.22 | 0.16 |

## What this does not cover

One card, one room, one hour of the day, and no light that changes fast: a longer memory answers a lamp
or a door later, and that was not measured. The grass scene and the variant of the village are not in
the tree. A look is the owner's to accept, so the settings stay off.
