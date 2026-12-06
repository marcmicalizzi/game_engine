# The trail where a sward's shadows move (R317)

Roadmap R317, 2026-12-05. The owner, 2026-12-04, after walking G237's meadow with G249's two
switches on (`renderer.sward.caster_m=12`, `renderer.sward.contact_m=0.5`): "there's a bit of
trailing with the accumulation, but the shadows help a lot". This page says where that trail is,
why R272's witness ([light under accumulation](light-under-accumulation.md)) does not take it, the
second witness built for it behind `renderer.reconstruction.light_moments` (off), what the case
measured and what it costs. The rule that follows is on the subsystem page
([renderer](../subsystems/renderer.md#light-that-moves-over-a-still-surface)).

## Where the trail is

G237's meadow (`<local>/sward/g237-meadow/scene.json`, its own derived-data root, the staging's
`materials-b69`), batch 84's gated `engine-view` (e8400412) copied out, offscreen at 3840 × 2160,
`--raster rt --shadows rt`, the bounce with the guide and the memory, micromaps, the flora's motion,
`renderer.sward.transmission` on, 18 h, `--terrain-far 0`, the eye held 1.7 m up facing the low
sun (the coordinator's `path-west`, as on 2026-12-04). Each flight is 36 frames with every frame
captured (`--capture-every 1`); an accumulated flight and a flight with the accumulation off draw
the same frames (the world clock is the frame's index), so the difference at the last frame is
what the history holds that the frame does not. 2026-12-05 00:59 to 01:11 local, about 30 GB free
physical, 26.5 GB free on the card, other rows' builds on the CPU (counts and codes, never times).

The trail at age `a` is the mean |accumulated − fresh| luma (display codes) over the pixels whose
fresh light changed by over 24 codes between frames `last − a − 1` and `last − a` and held within
12 codes since; the floor is the same over pixels whose fresh light never moved by 6. Classes from
the last frame's ids: the ground (the two terrain tiles under the eye) and everything else (the
sward's patches and the trees). **The ground's tiles are not rigid to the accumulation**: this
meadow's terrain is drawn as terrain levels (the report's `rings.layout` is `tiles`, and its
`time_lapse.levels` are filled), and a terrain level's tile is an instance whose positions the
deformed-vertex pool's terrain stage writes (`gpu_scene.cpp`, the terrain level's `DeformDesc`), so
its `InstanceDesc::deform` is not `k_invalid_deform` (below, "On the meadow").

| class, flight pair | pixels changed at age 1 | trail at age 1, 2, 4, 8 (codes, of a step of about 50) | floor |
|---|---|---|---|
| ground, both switches on | 38,240 | 21.6, 19.4, 14.4, 9.9 | 1.13 |
| ground, both off | 11,246 | 14.0, 13.1, 8.9, 6.1 | 1.02 |
| the rest, both on | 368,478 | 17.3, 14.8, 11.8, 9.6 | 5.28 |
| the rest, both off | 301,042 | 17.3, 14.6, 11.5, 8.9 | 5.22 |

**The trail is the blades' shadows on the bare soil.** On the ground the switches bring 3.4 times
as many pixels whose light changes in a frame, and the accumulation keeps about two fifths of the
old light a frame later and a fifth eight frames later: the crisp stripes of a fresh frame are a
smear of the last few positions in the accumulated one (the crops beside the flights). On the
blades the trail is the same with the shadows on and off: what trails there is the swaying blades
themselves (a blade over a blade of the same instance, under the motion match), not their light,
and it is a row of its own (R322).

**Why R272's witness does not take it.** With `renderer.reconstruction.light_follow=clip` the
last frame differs from `off` at 145,030 pixels, 109 of them by more than 2 codes (at most 9): it
took almost nothing. That is no more than two flights of one setting differ by here (this branch's
`light_moments=3` against off below: 154,532 and 289), and the reason is not its test: it asks only
rigid pixels, and on this meadow the soil is not rigid (above, and "On the meadow"). What its test
would do with the soil is read offline, over the fresh flight's frames at the pixel's own place (no
reprojection, no offsets between them): its test is that last frame's sample lies outside the least
and greatest of this frame's 3 × 3; the blades' shadows on the soil are stripes two to five pixels
wide, so every 3 × 3 near them holds lit and shaded samples. On a 900 × 250 crop of the bare soil,
2.72 % of the pixels a frame halve or double their light (0.59 % with the switches off), and the
3 × 3 test would take 9.7 % of those. That is the reason a second witness is wanted where the soil
is asked, as the comb's case below shows on a rigid ground; it is not what the engine did here.

## The second witness: a pixel's own samples over time

What tells light that changed from the offsets' own variation is not this frame's neighbours but
the pixel's own history of samples: on a still surface the offsets and the texture at the mip's
limit give a pixel a spread of samples that is the same from cycle to cycle, and a shadow arriving
puts a sample outside it. That is the temporal half of SVGF's moments (Schied et al. 2017, read for
R194 through Falcor's `SVGFReproject`; the moments there feed the spatial filter's variance, here a
test) and the shape of FSR 2's shading change detection (a luminance history per pixel, read for
R272); A-SVGF's gradient samples would be the exact form and need a sample at last frame's place,
which this renderer's offsets never give (R272's page).

`renderer.reconstruction.light_moments` (standard deviations; 0, the default, off) keeps for each
pixel the mean and mean square of its own samples as shown (Y, two halves) and a count, 8 bytes a
pixel in one buffer each thread reads and writes for its own pixel (66 MB at 3840 × 2160, 199 MB at
11520 × 2160, only while on). At a pixel whose surface is the one it was last frame, rigid, never
moved by the host and still on the screen (R272's still test):

- a sample **strays** when it lies further from the mean than `light_moments` deviations and than
  `light_margin` of the brighter (R272's slack, 0.25), once the pixel has two samples and the
  frame's blend is past its running mean;
- a stray is **pending** for a frame and kept out of the moments, so the next frame is judged
  against the light before it; **a second stray the same way** restarts the pixel: its history is
  not taken (this frame's sample alone) and the frames after it are a running mean until the count
  reaches the blend's length. A thin texel or a glint the offsets hit once a cycle strays once, not
  twice running;
- anything else is folded into the moments at the blend's weight (the running mean while short).

A pixel that is not still (it moved past the match, its instance changed, the host moved it, its
slot is fresh) starts its state again and keeps today's rules. The frame's gate is R272's (a pool or
a moved instance). The census counts its restarts with R272's (`history_witnessed`).

**What it does not reach.** A sward's blades are deformed and are not asked: on G237's meadow what
trails there is their sway (above). **Nor was a terrain level's ground** until the second leg: the
pool's terrain stage draws it, so on a scene whose terrain is drawn as levels (G237's meadow, the
forest) neither witness asked the soil at all ("On the meadow"); since then a level's tile is
asked on a frame whose levels are last frame's ("Where the witnesses stop"). A pixel an edge straddled before the shadow moved has a spread
that covers both lights and keeps the blend's trail. The first frame of a change is always the old
light's (the stray is pending). **The witness from the sun's ray** (R278: the resolve's sun query
knows whether what it hit moved) is still the exact form; it needs a word the resolve writes, and
every file the resolve includes is R316's tonight, so it is not built here.

## What the case measured

`light_trail_tests.cpp`, "thin shadows that jump over a still ground": a comb of sixteen bars
6 cm square and 3 m long casts stripes of 2.6 pixels with gaps of 4.3 on the rigid ground at
512 × 288; at frame 16 of 32 the host moves it by half its period and holds it, so every striped
pixel's light flips. The trail at age `a` is the mean |accumulated − fresh| luma over the ground
pixels that flipped by over half the contrast and were steady in the fresh frames for the eight
before; the fresh frames are drawn at the cycle's first offset (a reset starts the phase again).
msvc-debug, RTX 5090, 2026-12-05 01:28 to 01:36, other rows' builds beside (counts and codes only):

| rule | trail at age 0, 1, 2, 4, 8, 15 (codes; 964 px flipped) | a quarter of the contrast off at age 4 |
|---|---|---|
| off (main) | 37.7, 34.2, 30.8, 25.7, 17.9, 10.4 | 953 px |
| `light_follow=clip` (R272) | 31.3, 24.0, 21.6, 18.3, 13.0, 8.1 | |
| `light_moments=3` | 36.3, 7.5, 7.6, 6.7, 5.3, 4.4 | 283 px |

On the weaker tier (`ENGINE_GFX_TEST_DEVICE=titanxp`: the cascaded maps, no bounce; 954 px
flipped) off leaves 35.7, 32.2, 29.0, 24.0, 16.4, 9.2, `clip` 30.5, 22.9, 20.6, 17.2, 12.0, 7.1 and
`light_moments=3` 35.2, 6.8, 5.9, 5.3, 4.1, 3.3. The case holds the witness to under a third of
main's trail at age 1, under half of it and under R272's at every age after the jump, and, since
those are ratios that pass if both grow worse together, under 1.25 × 7.56 codes at every such age
(the largest measured, at age 2 on the RTX 5090).

Age 0 is the old light's by design (the stray is pending). **A fifth to three tenths of the
flipped pixels are never taken** (283 of the 964 are still a quarter of the contrast off at age 4
on the RTX 5090, 208 of 954 on the weaker tier), and they carry what is left: they are pixels a
stripe's edge crossed under the accumulated renderer's offsets, so before the jump their own samples were of both lights (a spread
of half the contrast), and after it every sample is one of those two values, inside the spread. A
sample-by-sample test cannot see that; what changed is how often each light comes, which takes
several samples to tell from the offsets' own pattern, and the blend's trail is about that long.
Taking the confirmation out (one stray restarts) left the same residual (6.1, 7.5, 7.3, 6.8, 5.8,
5.3), which is how it was told from a slow confirmation. The meadow's stripes are two to five
pixels wide, so there a larger share of the soil is such pixels than in the comb; the simulation
that predicted a trail of 1.3 codes on the meadow's soil (`23.9 → 1.3`) was run over fresh flights,
drawn at one offset, and had no such spread.

The pairs that must not move: a still shadow's edge over a still ground (R272's case) differs at no
pixel with the witness on and takes none; a still view whose frames vary (the bounce's own noise)
has the same roughness with the witness on as off, 0.502 against 0.502 codes rms, with 0.52 pixels
a frame taken (R272's clip 0.99 and cut 4.04 on the same view); and the comb's own pixels, an
instance the host moved, are never asked and differ at none. **What those pairs cannot show**: the
still edge is the same picture in every frame on the rays (0 codes rms), and the still view's
spread a pixel is far under the margin (0.5 codes rms), so on both it is `light_margin` (a quarter
of the brighter) and not the deviations that keeps noise from restarting a pixel, and the witness
judges only the 23 frames after the blend leaves its running mean. A view whose own samples spread
by more than a twelfth of their brightness (a low sample count, a glinting texture) is where the
deviations decide, and where a restart on noise alone would cost the still picture its
convergence; no case flies one yet.

## On the meadow

The same meadow, flight and measure as above, flown with this branch's `engine-view`
(msvc-release, 2026-12-05 03:00 to 03:10, 23 to 32 GB free physical, other rows' builds on the CPU):
the accumulation with `light_moments=3`, without it, and the frames drawn fresh. **The witness took
almost nothing**: the last frame differs from the flight without it at 154,532 pixels, 289 of them
by more than 2 codes (at most 22), about what R272's `clip` changed there (145,030 and 109), and the
trail on the ground is the same to the hundredth, 21.5, 19.4, 14.4 and 10.0 codes at ages 1, 2, 4
and 8 over 38,238 pixels. The picture with it on draws as without it (the capture was opened).

**Nor did it with its test made as loose as it goes** (06:15 to 06:20): `light_moments=0.01`, and
that with `light_margin=0.05`, left the ground's trail the same to the hundredth and differed from
the flight without it at 177 and 112 pixels by over 2 codes. A threshold cannot be what stops it
there, so **the switch is inert on this meadow: the soil's pixels are not asked at all**. Before
the witness is consulted a pixel must pass, in order: the frame's gate (a deformed-vertex pool or a
moved instance: open here, the sward is drawn through the pool), a history and the names this frame
(the census counted every pixel trusted on every frame), a surface that is not the sky, a fresh slot
or a pair past the table, a valid motion vector, **rigid** (its instance's `deform` word is
`k_invalid_deform`), the same instance as last frame at the pixel, within the motion match, and
never moved by the host. A swaying blade over the soil fails the same-instance test only where a
blade covers it in one of the two frames; the soil itself fails **rigid** everywhere, because this
meadow's ground is terrain levels, which the pool's terrain stage draws (above). That is read from
the code and the flights' reports, not yet shown by a flight; it is the same for R272's witness,
which shares the tests and changed as little (above), so the step-1 reading that its 3 × 3 is what
stops it here does not hold either. The second leg showed it and asked the soil (below, "Where
the witnesses stop").

**What it costs.** Three interleaved pairs of 300 frames (`off`, `on`, `on`, `off`, `off`, `on`;
2026-12-05 03:10 to 03:44, other rows' builds and a test run on the CPU, 12 to 25 GB free
physical, so a bound and not a cost): the frame passes' GPU median 0.809, 0.813 and 0.810 ms
without, 0.835, 0.836 and 0.836 ms with, about +0.025 ms at 3840 × 2160 on the RTX 5090, outside
the pairs' own spread (the three medians a side lie within 0.004 ms; each flight's 10th to 90th
percentile is 0.01 to 0.05 ms wide); the frame's span did not resolve it (17.9 to
18.3 ms either way). The card drew 16 to 19 W through most of each flight, which was the scene's
load, so no watts are given for the frames. The census (`renderer.reconstruction.census`, which
alone costs 2.5 ms here) counted every pixel trusted on every frame, so the frame's names were not
what stopped it. Memory: the one buffer, 66 MB at 3840 × 2160, only while on.

## Where the witnesses stop (R317's second leg)

Batch 86, 2026-12-05. **Shown on the meadow.** `renderer.reconstruction.witness_view` (off; a
measurement, not a picture) draws every pixel of a terrain level's ground as the colour of where
the witnesses' one still test stopped (`why_not_still` in `accumulate.slang`, in the order the test
runs: names, then rigid, then the same instance at the pixel last frame, then the match and the
host's moves), cyan where it asked and white where a witness took the pixel, and everything else
black; a capture is counted by colour. G237's meadow as above (`path-west`, 18 h, both of G249's
switches, the owner's settings, 36 frames, `light_moments=3`), this branch's `engine-view`
(msvc-release), 2026-12-05 22:05, other rows' builds and test runs on the machine: at the last
frame the ground is 1,269,991 pixels, of which **95.73 % asked and 0.83 % taken**, 3.44 % refused
because another instance (a blade) stood at the pixel in one of the two frames, and none for any
other reason; frames 11 and 23 read the same within half a point. **Main's code refused every one
of them as not rigid**: its rigid test runs before the same-instance test and a terrain level's
tile is never rigid, which is why both switches were inert there.

**The still test now asks a still terrain.** A terrain level's tile is drawn by the pool's terrain
stage alone (the stage never runs beside another), and its vertices are a function of its level's
description (`gfx::TerrainLevelDesc`: the two fields' windows and addresses, the blend, the hole,
the padding, the skirt, the flags). `GpuScene::terrain_prepare` compares each level's description
with the one it wrote the frame before, to the byte, and the frame's copies into the fields: where
every level is as it was and nothing was copied, `GpuScene::terrain_still()` is true, the
accumulation's frame carries `k_accumulate_terrain_still`, and a pixel whose instance has
`InstanceDesc::terrain` set (1 + its level; read at byte 88, no field and no bit taken there) passes
the rigid test. A time-lapse that blends, a ring that re-centres or a field that arrives makes the
frame's flag false, and the frame is judged as before. One flag for every level, not one a level: a
world tile's border names a coarser level's vertices (`k_terrain_level_named`), so a level's tile
is still only when the level it names is too, and the cases where only some levels move (a dune
time-lapse) move every level. R272's witness reads the same test, so it asks the soil too.

**The meadow again** (the same flight, the trail measured as above over the view's ground mask,
against one flight drawn fresh by this branch; main is batch 85's gated `engine-view`, 027a6190,
flown the same hour; 22:13 to 22:54, 16 to 20 GB free physical, other rows' builds and device tests
on the machine; codes, so no time is claimed):

| ground, sward's shadows on | trail at age 1, 2, 4, 8 (codes; 35,211 / 29,851 / 22,968 / 14,707 px) | floor |
|---|---|---|
| main, `light_moments=3` | 21.67, 19.44, 14.62, 10.29 | 1.12 |
| main, `light_follow=clip` | 21.67, 19.44, 14.62, 10.29 | 1.12 |
| this branch, both off | 21.67, 19.44, 14.62, 10.29 | 1.12 |
| this branch, `light_moments=3` | 16.97, 12.96, 9.19, 6.84 | 1.03 |
| this branch, `light_follow=clip` | 20.21, 16.65, 11.17, 6.28 | 0.77 |

Main's two switches and this branch with both off are the same to the hundredth on the ground (the
switches asked nothing there); everything that is not ground is the same in all five (17.39, 14.97,
12.06, 10.04 codes). With the soil asked the second witness takes a fifth of the trail at age 1 and
a third at ages 2 to 8; R272's clip takes less at first and as much by age 8. **What is left** is
what the comb's case left (above, "What the case measured"): age 0 is the old light's by design, and
a pixel a blade's shadow's edge crossed under the offsets before it moved holds both lights in its
own samples, so no sample after it strays; on this soil the stripes are two to five pixels wide, so
such pixels are many. The floor of this table is two flights that draw the soil alike, not two
flights of one setting: this branch with both off against main with `light_moments=3` (which asks
no soil, but does ask rigid pixels elsewhere) differ at 128,582 pixels of the last frame, 39 of
them by over 2 codes (at most 7). **Both switches off draw main's picture** within the floor of two
flights of one binary (the read of 2026-12-06 05:45, the still view below at the owner's start
pose, 60 frames, both sides copied out with one `--ddc` root: this branch against batch 85's gated
`engine-view` differ at 121,751 pixels, 51 by over 2 codes, at most 8; two flights of this branch
with both off differed at 137 by over 2 codes, at most 10).

**On a still view** (the same pose and settings with `renderer.flora.motion=false`, 60 frames, so
nothing moves and any change a witness makes is noise; 23:05 to 23:45): `light_moments=3` against
both off differs on the ground at 853 pixels by over 2 codes (rms 0.47 codes), `light_follow=clip`
at 19,455 (rms 1.74); two flights with both off differ at none there (rms 0.07) and at 137 pixels of
the whole frame. Off the ground the second witness already differs at 85,609 pixels by over 2 codes
(at most 177), on main's code as much as on this branch's: thin rigid features (tree crowns, the far
sward's blades with their motion off) restart on samples that are their own offsets' spread, not a
light's change. That is not this leg's (the soil adds 812 pixels to it); it is **R328**.

**Held by a case** (`light_terrain_tests.cpp`, the dune field of `terrain_motion_tests` drawn as
levels at 320 × 180, the sun 5° up and a two-hour jump at frame 16 of 32, against a renderer whose
history is reset every frame; RTX 5090, msvc-debug, 72 s): over the 3,983 pixels the jump changed by
more than 24 codes, the trail at ages 0, 1, 2, 4, 8, 15 is 24.41, 21.71, 19.37, 15.43, 9.96, 4.79
codes with both off, 1.07, 0.65, 0.61, 0.54, 0.45, 0.36 with `clip` and 24.41, 0.18, 0.07, 0.13,
0.15, 0.21 with `light_moments=3` (on a jump the second witness waits a frame, by design). **With
the one line that sets `terrain_still` taken out** the same case fails: both witnesses take nothing
and `clip`'s trail at age 1 is 21.71. A second case flies the field with no jump and holds both
switches to the bytes of a flight with them off, with nothing taken.

**What it costs** (three pairs, this branch's `engine-view` msvc-release, `light_moments=3` against both off, flown off, on, on, off, off, on along `path-west` at 4K with the owner's settings, 1,200 frames each; 2026-12-06 02:53 to 03:24, others' CPU 21 to 67 %, another row's tests running beside, other rows' device cases on the card between flights, so upper bounds): the frame passes, the accumulation among them, take 0.816, 0.814, 0.821 ms (median) off and 0.851, 0.847, 0.847 on, **+0.03 ms a frame** in every pair; the frame's GPU total moves by less than the pairs differ from each other (17.12 to 17.49 ms), and the card draws 424 to 427 W off and 421 to 427 W on (`nvidia-smi dmon`, samples at 50 % SM or more). The accumulate module's compile is 288 MB and 1.4 s (`accumulate.cost`, this branch's msvc-release build); no build of this base was read for a before, and the nearest, an msvc-minimal build of 2026-12-01's main, read 287 MB and 1.5 s.

**To see it** (once this is installed; the flights above are this command offscreen along
`path-west`, every root named, and their captures were opened): stand where the flights stood,
facing the low sun over the soil between the blades, and run it twice, the second time without the
last `--tunable`:

```powershell
& "$env:ENGINE_LOCAL_ROOT\bin-interactive\engine-view.exe" --scene "$env:ENGINE_LOCAL_ROOT\sward\g237-meadow\scene.json" --ddc "$env:ENGINE_LOCAL_ROOT\sward\g237-ddc" --materials "$env:ENGINE_LOCAL_ROOT\staging\v41\materials-b69" --interactive --start 8,1.7,0 90,-4 --terrain-far 0 --time-of-day 18 --time-rate 0 --raster rt --shadows rt --tunable renderer.gi.mode=bounce --tunable renderer.gi.guide=true --tunable renderer.gi.memory=true --tunable renderer.shadow.micromaps=true --tunable renderer.flora.motion=true --tunable renderer.sward.transmission=true --tunable renderer.sward.caster_m=12 --tunable renderer.sward.contact_m=0.5 --tunable renderer.reconstruction.accumulation=on --tunable renderer.reconstruction.light_moments=3
```

The trail was on the bare soil a few metres ahead, **in the lower right of the view** (the path's
edge right of the grass; `--start 8,1.7,0 90,-4` is `path-west`'s pose, so the flights above are
this view), where the swaying blades' shadow stripes cross it: without the witness each stripe
drags a soft grey wake as it moves; with it the stripes stay crisper and nearer a fresh frame, and
their edges carry a fine speckle of single samples where the history restarted. The read flew the
command offscreen from that pose on 2026-12-06 (150 frames, both captures opened): the two differ
by over 2 codes at 109,669 of the 576,000 pixels of that corner of soil and at 330 of the
2,688,000 of the grass band. The blades themselves trail as before (R322), and on a still
view the crowns and the far sward may shimmer slightly with the witness on (R328).
