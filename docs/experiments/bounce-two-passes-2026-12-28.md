# The bounce in two passes, and what a dim room's noise is (2026-12-28)

What `renderer.gi.split` (R564), `renderer.gi.hit_read_one` (R562, a cheaper read of the cache at a
hit and a biased one) and `renderer.gi.tile_windows` (R561) cost and look like together, and whether
the wind is what makes a room's bounce restless. All three are off by default
([renderer](../subsystems/renderer.md), "Indirect light").

**The machine**: an RTX 4070 Laptop GPU (8 GB), driver 621.47, 50 to 67 °C, no other GPU work,
`msvc-release`, offscreen at 1920x1080, `--raster rt --shadows rt --rt-budget-mib 1024`, accumulation
on. No test suite, no other card and no window was run for this page.

## What the pass costs

`gi sample` plus `gi hits`, in ms: the median of 200 frames after 200 of warm-up, two flights a variant,
the second in the reverse order; the two agree within 0.05 ms. The record is the exact one of 80 bytes.
*Calm* is `renderer.gi.guide` and `renderer.gi.memory`, both off by default. The grass is
`pool-under-trees` with sward on its banks; the room is the village's house 0 by day, held inside.

| | grass, trees and water | the dim room |
|---|---|---|
| rays a frame | 577 thousand | 801 thousand |
| of them escaped, lighting nothing | **62 %** | **8 %** |
| one pass | 6.57 | 3.88 |
| the split alone | 3.75 | 4.20 |
| the one probe alone | 4.75 | 2.85 |
| the tile order alone | 5.96 | 3.70 |
| the one probe and the tile order | 4.29 | **2.77** |
| all three | **2.70** | 3.24 |
| one pass, calm | 6.97 | 4.40 |
| the one probe and the tile order, calm | 4.67 | 3.22 |
| all three, calm | 2.82 | 3.53 |

**The split pays where rays escape and costs where they do not.** In the grass two lanes in three have
nothing to light and the split gives them back; in the room nearly every lane shades, none is freed,
and the list and the second pass are overhead: 0.3 ms alone, 0.5 beside the other two. No one
setting of it is best in both, so a scene, or a frame by its own share of escaped rays, would have
to choose (R566). Two scenes are two points; the share where it breaks even was not looked for. The
shares above were counted by an instrument that is not in the tree; since then the split counts its
hits, and `renderer.gi.log` prints `hits` beside `rays` (the rays from the eye among them, which
bring no light of their own, so its share is not quite the table's).

**What the list holds in memory**: 152.7 MiB a view at the default `renderer.gi.rays_per_frame`,
about 458 MiB for three views, made at the load whatever the frame then asks of it. None of it is
made with the split off.

**The record at 48 bytes** (direction and barycentrics in 32 bits each, two values as halves), the
split alone and all three: 3.71 and 2.67 ms in the grass, 4.06 and 3.09 in the room, so 0.03 to
0.04 and 0.14 to 0.15 ms less. It moved 1,479 pixels of a grass frame by at most 6 codes. The
exact record was kept.

**The picture.** Frame 60 at 1920x1080 with young rays on and a cache of 1,024 MiB, in both scenes: the
split against one pass, with the full read, with the one probe, and with the full read calm, is the
same to the byte, as one pass is to itself run twice. That size cannot show the fault R500 names: the
young half of the default budget has 868,928 places there for 691,200 windows, so it never runs out.
At 3840x2160 it has as many for 921,600 and can, and which pixels then go without is the order the
threads arrive in, which the two forms do not share. Neither the bytes nor the times were tried there.

**Hits a cell**, were a hit cell to be lit once: distinct cells the hits of a frame fall in, at the
level each hit reads and at the three above it, with the hits a cell.

| | hits | own level | one up | two up | three up |
|---|---|---|---|---|---|
| grass | 220 thousand | 100 thousand (2.2) | 50 (4.4) | 21 (11) | 8 (26) |
| room | 737 thousand | 182 thousand (4.1) | 67 (11) | 26 (28) | 11 (68) |

The two tables below, and the noise after them, are of the three settings together. The redraws'
times are from before the split took today's young rule, which adds about 0.15 ms to each. The
brightness and noise figures below are as first written, before the one probe came to pass over a
cell with no folded sample; they are not known to have been taken again since.

**The lookup's redraws**, the grass scene, calm: up a level at the first empty corner 2.48 ms, no
redraw but the point's own cell 2.44, three redraws 2.63, six 2.76, the full read 3.16.

## The room's brightness under the one probe

The mean displayed level (codes, not light) of the pixels at codes 8 to 32, held inside, against the full read's 18.52:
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
| the three settings, calm | 0.020 | 3.19 | 0.147 |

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
