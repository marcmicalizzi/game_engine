# Light that moves under a temporal filter (R272)

Roadmap R272, 2026-11-29. The owner, walking the forest in a high wind with
`renderer.reconstruction.accumulation` on: standing still, the trees' shadows go very soft and show
the frames being averaged; in motion they look right. This page is the grounding for the mend: what
is published and shipped about lighting that changes under a temporal filter, what each method
needs and costs, the two witnesses this renderer can build, and what the case measured. The rules
that follow are on the subsystem page ([renderer](../subsystems/renderer.md#light-that-moves-over-a-still-surface)).

## The fault, as the accumulation states it

The accumulation clips a history towards this frame's 3 × 3 only where the pixel's surface moved
further than the motion match (`renderer.reconstruction.clip_moving` 1.25; `clip_still` 0), because
on a held view the clip took thin leaves out of far crowns (10.6 codes from the reference against
6.2: [renderer](../subsystems/renderer.md#sampling-over-time-the-accumulation), step 3). So under a
still ground nothing cuts a history short: a shadow that sweeps it is blended in at the weight of
0.1, half of an old place left after 6.6 frames and a tenth after 22. Standing still, every
place a frond's shadow has been in the last half second is in the picture at once; walking, the
ground's own motion is past the match and the clip runs, which is why motion looks right.

## What is published and shipped

Each source is marked **read** (the page or documentation itself, this session) or **not read**;
no number below comes from a source not read, and no code was read for this row.

- **SVGF**, Schied et al. 2017 (read for R194, through Falcor's `SVGFReproject`: its depth test is
  the accumulation's `depth_holds`). A temporal filter that holds a history to its surface by
  depth and normal and accumulates at a fixed weight: a light that changes over a still surface is
  exactly what it lags on. The 2018 paper names that as its cause of "lag and ghosting".
- **A-SVGF: gradient estimation for adaptive temporal filtering**, Schied, Peters and Dachsbacher
  2018 (**read**: the project page and abstract, cg.ivd.kit.edu; the full paper **not read**). A
  subset of the shading budget is spent on *temporal gradient* samples: last frame's surface
  samples are forward-projected into this frame and shaded again **with the same random
  sequence**, so their difference is the change of the signal and not its noise; the sparse
  gradient is reconstructed and sets a per-pixel accumulation weight, large where the signal
  changed abruptly (a light switched on or off, a highlight under motion). About 2 ms at 1080p on
  the hardware of its day. Inputs: last frame's surface samples and their seeds, the ability to
  shade a sample again. **What it needs here**: a sample this frame at the place a sample was drawn
  last frame. This renderer's offsets change every frame (Halton(2, 3) over sixteen phases), so a
  pixel's sample is never the one before; the same place recurs only once a cycle, sixteen frames
  apart, and keeping sixteen frames of samples is 530 MB at 3840 × 2160 for one channel. The
  witness built here is the cheap half of the idea: a change is called a change only where the
  offsets alone cannot have made it.
- **History rectification in TAA**: Karis 2014 (read for R158 leg 3) clamps or clips the history
  to the 3 × 3's colour box; Salvi 2016 (cited by R158) clips to the mean ± γσ in YCoCg. This is
  what catches a moving shadow on every moving surface already, and what `clip_still` 0 switches
  off under a still one. Its known cost is the one R158 measured: a box of nine samples that all
  miss a thin feature has no width.
- **NVIDIA's real-time denoisers (NRD)** (**read**: the README on GitHub; its licence file **not
  read**, so nothing of its code is used). SIGMA, the per-light shadow denoiser, takes the
  visibility ray's hit distance (0 where the surface faces away, at least FP16's maximum on a miss)
  and keeps a temporal history (`maxStabilizedFrameNum`, 0 disables it); the README says nothing of
  how it rejects that history for a moving occluder. REBLUR and RELAX have "embedded anti-lag" and
  take a per-pixel **history confidence** from the application (0 a reset, 1 full trust), which
  the README calls "essential to preserve the responsiveness" and says an application "should not
  rely solely" on the anti-lag. 0.40 ms and 56 MB at 1440p on an RTX 4080 for SIGMA. So the shipped
  answer is a witness from the renderer, which knows what changed, handed to the filter.
- **AMD FidelityFX shadow denoiser** (**read**: the SDK's manual page; licence page **not read**).
  For a mask of at most one jittered shadow ray a pixel: it says outright that "shadows can move,
  and this motion is not reflected in the velocity map", and answers with a **neighbourhood clamp**
  of the reprojected history to the local mean ± half a standard deviation, from moments over a
  17 × 17 neighbourhood (separable, over a bitmask of hits), always on. That is the clip at every
  pixel, with a wider window than a colour TAA has; the window is what keeps it from the thin-leaf
  fault, because a shadow mask has no thin leaves in it, only light.
- **FSR 2's reactive mask, its transparency and composition mask, and its shading change
  detection** (**read**: the SDK's manual page). The reactive mask (0 to 1, capped near 0.9) marks
  what has no footprint in depth or motion (particles, alpha-blended objects) and moves the blend
  towards the current frame; the composition mask removes the "locks" that protect thin features.
  Beside both, FSR 2 **detects shading changes itself**: it keeps a luminance history of three
  frames (with a stability factor) and unlocks a pixel whose luminance changes abruptly, distrusting
  locks where the neighbourhood's luminance varies widely. That is the nearest shipped form of the
  witness built here: a change of luminance at a surface the motion says is still.
- **DLSS's documentation** (**not read**).

## Two witnesses

**(a) A witness from the sun's ray** (designed, not built tonight). The resolve's sun query
(`shadow_visibility` in `visibility_resolve.slang`) knows, when its ray hits, which instance it hit
(the committed instance's custom index is the scene instance), and so whether that is an instance
that moved (a deformed instance under a wind that is not zero, an instance in the moved table). A
bit a pixel carried to the accumulation, this frame's and last frame's at the tap, would say
"what cast on this pixel moved" and cut or clip there and nowhere else. **What it costs, and why
it waits**: the resolve writes no word with a spare bit (its outputs are the linear colour, whose
alpha is the stand-in sky's mark, and the channels the debug views use), so it is a new target or a
new word: one bit a pixel is 1 MB at 3840 × 2160 kept twice; reading the hit's instance costs one
`InstanceDesc` load a shadowed pixel; and a shadow a pixel's ray did not hit this frame but did last
frame (the ground a frond's shadow just left) needs last frame's bit, which the accumulation has to
keep. The cascaded maps have no instance in them, so on the vertex tier (the baseline machines) this
witness sees nothing: the maps would need an id target of their own. And every build of it is the
resolve's heaviest module (eight minutes and 30 GB of slangc tonight, F31). It is the right form
where it can be had; it is a row of its own.

**(b) A witness from the accumulation's own samples** (built, `renderer.reconstruction.light_follow`,
off). The pass keeps each frame's sample as shown (its Y, one f32 a pixel) and, at a pixel whose
surface is the one it was last frame (the same instance at the pixel), rigid, never moved by the
host and still on the screen, asks whether last frame's sample lies outside the least and greatest
of this frame's nine by more than the margin (`light_margin`, a quarter of the brighter). The
offsets move a sample by under a pixel, so a still picture's last sample is bracketed by this
one's 3 × 3; one that is not saw other light. Then the pixel is clipped as a moving pixel is
(`clip`) or takes this frame's sample alone (`cut`). It needs no word from the resolve, so it
answers to any change of light over a still surface, on both tiers, whatever its cause: the sun's
shadow from a moving caster, and also **the fires' flicker and the bounce's change over rigid
ground, which it takes too when the frame's gate is open** (a flicker that moves a pixel's Y by
more than a third of the brighter takes the lit pool's pixels that frame). It runs only on a frame
where something that casts can move (a deformed-vertex pool, an instance the host moved), so a
scene where nothing can draws the same bytes; but **the gate opens when a pool exists**, so in the
forest it is open on every frame, wind or no wind. It keeps 8 bytes a pixel while the switch is
on: 66 MB at 3840 × 2160 and **199 MB at the owner's 11520 × 2160**; nothing while it is off.

**What it does not reach, and what it risks** (the row's open questions, 2026-11-30):

- **A deformed surface is never asked.** The rigid test leaves out every instance with a deform
  word, and a sward is a deformed field, as water is: lit ground covered by grass is helped only
  where the grass itself moves past the motion match, and in a breeze it does not. So the owner
  judges it on bare ground, a path, rock or a trunk beside grass, not on the grass; a shadow on
  grass is what the witness from the sun's ray (a, row R278) would reach. A swaying tree's own
  leaves are not asked either (R194's crowns are not asked; the palm case holds its own pixels
  within two codes of `off`, below). A crown drawn as a rigid instance (a far form or impostor, a
  tree with no deform record) **is** asked, and its leaves over its own leaves are one instance:
  the thin-leaf fault could come back there under `clip`. Not measured tonight.
- **An edge slower than about a pixel a frame** is a change the offsets could have made and is
  only partly caught: at 0.54 pixels a frame the box's trail at age 1 is 25.9 codes with `clip`
  against 34.1 with `off` (the table below).
- **A pan slower than the motion match** (0.25 pixels a frame) is compared at the same pixel
  without reprojection, and last frame's sample can then lie up to 1.25 pixels from this frame's
  centre, past the 3 × 3: a hard edge on a rigid surface can be taken under such a turn. Under
  `clip` that is a clip a moving pixel would have had anyway; under `cut` the pixel shows one raw
  sample.
- **The frame's own noise.** The witness compares last frame's raw sample with this frame's raw
  3 × 3, so noise that moves a pixel's Y by a third between frames (the bounce's samples, a
  one-ray penumbra, a sub-pixel glint or texel at the mip's limit) takes still pixels too, and
  each one taken is clipped or restarted. What a still view whose frames vary measured is below
  ("A still view whose frames vary").

## What the case measured

`systems/renderer/tests/light_trail_tests.cpp`, `msvc-debug`, the RTX 5090, 2026-11-29 22:20 to
22:40 local, other rows' compiles beside it (counts and codes, never times). Two renderers of one
scene in lockstep, one accumulating and one drawing every frame from a reset; the trail at age `a`
is the mean |accumulated − fresh| luma over ground whose shadow came or went `a` frames before the
last and held since, outside the edge's 3 × 3 (the method is `trail_tests.cpp`'s). The bound is
`trail_tests.cpp`'s, the floor plus a twentieth of the contrast. The edge's speed is the shadow
centroid's (the box) or changed pixels over edge pixels (the palm), in this picture's pixels.

| codes at age 1, 2, 4, 8 | edge, px a frame | main's rule (`off`) | `clip` | `cut` |
|---|---|---|---|---|
| a box 4 m up, 512 × 288, 0.03 m a frame | 0.54 | 34.1, 31.5, 25.3, 16.0 | 25.9, 21.0, 14.3, 7.7 | 19.3, 18.2, 14.4, 7.7 |
| 0.1 m a frame | 4.6 | 33.7, 30.9, 24.7, 17.1 | 1.70, 0, 0, 0 | 0.90, 0, 0, 0 |
| 0.2 m a frame | 6.8 | 29.2, 25.9, 21.8, 14.9 | 1.44, 0, 0, 0 | 0.25, 0, 0, 0 |
| 0.4 m a frame | 13.6 | 24.6, 22.1, 18.0, 6.2 | 0.86, 0, 0, 0 | 0.73, 0, 0, 0 |
| the palm, 960 × 540, a breeze (0.5) | 0.43 | 7.37, 9.42, 4.48, 3.00 | 3.70, 4.96, 2.69, 1.24 | |
| a strong wind (1.5) | 0.73 | 7.27, 7.86, 4.75, 2.86 | 1.70, 2.09, 1.11, 0.41 | |
| a gale (3.0) | 0.88 | 6.44, 7.06, 4.29, 2.76 | 1.81, 1.32, 0.32, 0.15 | |

Contrast 45.8 codes (the box) and 40.5 (the palm), floors under 0.02; the bound is 2.3 and 2.0.
The palm's figures are on the ray-traced tier; the palm's clock steps a fifth of a second a frame
as `trail_tests.cpp`'s does, so its fronds' shadows move at about a pixel a frame here and several
at 3840 × 2160. **The first build witnessed only the pixel whose own samples showed the change**,
and left a tenth to two fifths of the contrast where the edge landed (17.8, 13.7, 9.8, 8.9 codes
at 4.6 pixels a frame; 4.8, 4.5, 2.7, 3.5 at 13.6): those pixels hold both lights in their 3 × 3
the frame the edge arrives, and nothing changes at them after. Taking the pixels beside a
witnessed one for a frame more brought every age past the first to 0. **`clip` and `cut` agree**
wherever the ground is flat, because a uniform 3 × 3 clips to its own mean; `clip` is the one to
walk first, because on a textured ground it keeps what of the history lies inside the box, where
`cut` shows one frame's sample and its aliasing.

**The vertex tier and the cascaded maps** (`ENGINE_GFX_TEST_DEVICE=titanxp`, 2026-11-30 01:00 to
01:09): the maps draw the palm's swaying poses into their atlas, so its shadow moves as on the
rays, filtered by the maps' 3 × 3 PCF (contrast 35.1 codes). The box: 33.6, 30.4, 24.8, 17.0 with
`off` to 1.49, 0.37, 0.09, 0.18 with `clip` at 4.6 pixels a frame, and 24.3, 21.8, 18.0, 6.2 to
1.68, 0.11, 0.42, 0 at 13.5; the palm in a gale 6.51, 7.13, 4.36, 3.52 to 2.44, 2.46, 1.29,
0.86, and in a breeze 8.47, 10.3, 6.44, 4.52 to 7.53, 9.58, 6.07, 3.76: the maps' penumbra is a
gradient a few pixels wide, so a slow edge is bracketed by its neighbours more often than a ray's
step is. The still edge is the same bytes on this tier too (0.15 codes from the mean either way).

**Taken out to see it fail** (the mend's line, `witnessed = light_mark || beside`, set false): the
`clip` and `cut` flights draw `off`'s figures to the hundredth and the case fails at 4.6, 6.8 and
13.6 pixels a frame.

**What a mend must not roughen.** The box held still for two cycles, the host's move made once in
place so the witness is gated on: the 32nd frame is **the same bytes** with `clip` and with `cut`
as with `off` (0 pixels differ; the census counts nothing taken), and all three stand 0 codes rms
from `mean` mode's converged frame over the 47 pixels of the shadow's edge (0.15 on the vertex
tier, all three alike). The ray-traced sun's edge on this flat ground is the same in every offset's
frame, so this shows nothing about a frame that varies: the next part does.

### A still view whose frames vary

The still edge above shows nothing about a frame that varies. So a second still view whose frames
do vary (`light trails: a still view whose frames vary ...`, the reader's first finding): the
ground and the box sample a grey noise texture, 512 texels square, one value a texel from 0.15 to
0.85, a texel about a pixel wide from the held eye (the mip's limit, where the offsets change most);
the bounce on where the device traces (`renderer.gi.mode bounce` with the guide and the memory: its
cache's samples change every frame); the box moved once in place by the host so the gate is open;
nothing moves. Each rule flies 32 frames and its last is held against `mean` mode's converged
cycle, rms luma over the ground away from the box. **The promise** written as a check: with nothing
moving, `clip` and `cut` stand no further from that picture than a quarter more than `off`.

| 512 × 288, 32 frames held | `off` | `clip` | `cut` |
|---|---|---|---|
| the RTX 5090, rays and the bounce: codes rms from the converged mean | 0.50 | 0.99 | 4.04 |
| pixels the witness took a frame (of 116,772 ground pixels) | 0 | 3,439 (2.9 %) | 3,439 |
| the vertex tier and the maps (`titanxp`), no bounce: codes rms | 0.50 | 0.99 | 4.05 |
| pixels the witness took a frame | 0 | 3,430 (2.9 %) | 3,430 (2.9 %) |

**The promise does not hold** (RTX 5090, `msvc-debug`, 2026-11-30 01:34, other rows' work beside
it; codes and counts, never times). With nothing moving the witness takes about 3 % of the still
ground a frame, from the frame's own variation alone, and the vertex tier, with the maps and no
bounce, takes as many and stands as far (01:50 to 02:15): so the cause is the texel at the mip's
limit under the offsets, not the bounce, and any textured rigid ground in the forest has it. Each
pixel it takes is set back: `clip` clips it as a moving pixel
(twice `off`'s distance from the converged picture) and `cut` restarts its history (eight times,
4 codes rms, which is grain the eye sees on a still textured ground). So the case is committed as
`may_fail`, the margin is not tuned to pass it, and the owner judges the switch knowing it: **on
textured, still ground `clip` roughens a little and `cut` visibly**. A witness that takes no noise
is the one from the sun's ray (a, R278); a wider margin would trade the shadow's trail back for
the noise, and is a measurement for after the owner's walk, not a fix.

### What holds the witness's own tests

The flights above compare ground only, so they would pass with the witness's rigid and
`ever_moved` tests taken out. The casters' own pixels hold them: the pixels that are the caster in
both rules' last frames, away from its silhouette (whose history read reaches the ground behind,
which the witness does change), are the same bytes with the switch on as off.

- **The palm** (a deformed instance, the rigid test): the pixels whose 5 × 5 is all palm, because
  its fronds move under a pixel a frame and the Catmull-Rom read takes texels up to two pixels
  away. **They are not the same bytes**, which the brief asked: 7, 2 and 2 of about 8,300 differ (in
  a breeze, a strong wind and a gale), and within the 3 × 3 24, 28 and 58 of about 14,000, by one
  or two codes. No palm pixel is asked; its history read still reaches ground whose history the
  witness changed, and the change spreads into the fronds' history by rounding. With the rigid
  test taken out 125, 107 and 265 of the 8,300 differ, and within the 3 × 3 242, 179 and 347, by
  up to 11, 18 and 29 codes. So the check is the gap between the two: no pixel inside the palm's
  3 × 3 more than two codes from `off`, which fails with the test taken out at every wind. The
  two codes are this run's guarded worst, said as such.
- **The box held still and moved once in place** (the still view whose frames vary, `ever_moved`):
  0 of its 26,390 pixels differ; with the test taken out 4,579 (`clip`) and 22,900 (`cut`) do, and
  the case fails. The moving box's own pixels are compared too, and are 0 apart either way: it
  moves past the motion match, so it is never asked whatever `ever_moved` says.
- **The census** (`FrameStats::history_witnessed`): nothing with the switch off or on the still
  edge, above zero on every flight where a shadow moved; with the word's count taken out of the
  shader the box case fails at 4.6, 6.8 and 13.6 pixels a frame and the palm case at every wind.
- The box case requires that at least three of its four speeds moved the shadow past the 3 × 3,
  so a drift measured wrong no longer skips its checks, and the still edge compares `cut` as well
  as `clip` (the same bytes as `off`, 0 codes from the mean, on the RTX 5090).

**How long the cases take**, `msvc-debug`, each less its wait for the card (the quieter of two
runs; others' builds beside them): the box 61 s on the RTX 5090 and 62 under `titanxp`, the still
edge 17 and 8, the varying view 26 and 11 (flown once, read by both its cases), the palm 110 and
89. The palm is over a minute and under two, so it stays a suite's case, and the file has its row
in `cmake/test-costs.txt` (215 s).

## On the forest staging

The staging (`scene-staging.json`, its own `--ddc` and `--materials-b69`), standing
(`standing-path.json`), `renderer.flora.wind_strength=3.0`, 3840 × 2160, `--raster rt --shadows
rt`, the bounce with `renderer.gi.guide` and `renderer.gi.memory`, micromaps, the accumulation on,
the fires' lights on, `msvc-release`, 2026-11-29 23:05 to 23:24 local, the CPU 33 to 100 % others'
and other rows' flights in the card's line between ours. The row's one flight of its own build
was that binary's first staging load, beside a copied-out main, so it is not a side of a pair and
no cost is taken from it: **the witness's cost is unmeasured**, and it stays off until the owner
has walked it and the pairs are flown. `light_follow=off` records nothing new (no buffer, no read)
and draws main's frame; that its pipeline costs nothing is by reading, not by a pair.

### The pairs (batch 80's measuring leg, 2026-11-30)

The row's tip before its last mend (`6422a5866`), `msvc-release`, one copied-out binary for every
flight, the same flags as above (`--time-rate 0`, `--terrain-far 6`, 300 frames on the standing
path), one lock a flight, 01:48 to 03:11 local. A first warm load was thrown away (every pipeline
from the driver's cache, no resolve module compiled). The machine was shared: every flight waited 6
to 15 minutes for the card behind other rows' device cases, others' CPU 19 to 100 %, 14.6 to 29.1 GB
free physical at the flights' starts, 18.8 to 19.5 GB in use on the card by all its clients; every
figure is an upper bound. **The staging is not the forest's present world** (an older copy: 4,236
meshes against the world's 6,950, older materials) and its sward is pre-cooked; these numbers are
the staging's.

**(A) The gale** (`renderer.flora.wind_strength=3.0`), milliseconds. GPU is the reconstructed
`gpu_ms.total`; "passes" is `gpu_ms.frame_passes` (the accumulation's zone and the frame's encode:
the accumulation has no zone of its own in the record).

| flight | GPU median | p95 | p99 | passes median | p95 | CPU median | wall median | device MiB |
|---|---|---|---|---|---|---|---|---|
| off, 1 | 17.091 | 17.315 | 17.609 | 1.585 | 1.643 | 1.407 | 17.383 | 13,459 |
| clip, 1 | 17.232 | 17.903 | 18.221 | 1.713 | 1.838 | 1.304 | 17.585 | 13,459 |
| off, 2 | 17.109 | 17.251 | 17.706 | 1.587 | 1.620 | 1.915 | 17.774 | 13,459 |
| clip, 2 | 17.142 | 17.264 | 17.644 | 1.615 | 1.647 | 1.243 | 17.420 | 13,459 |

`clip` less `off`: pair 1 +0.141 GPU median, +0.588 p95, +0.128 passes; pair 2 +0.033, +0.013,
+0.028. The two `off` flights differ by 0.018, 0.064 and 0.002, and the two pairs' differences
disagree by more than that, so **no cost is resolved at this noise**: on these two pairs `clip`
costs between +0.03 and +0.14 ms of GPU median and +0.03 to +0.13 ms of the frame's passes, bound
above by pair 1 (+0.59 ms at p95). A third pair is owed (the card's line would have run it past the
leg's clock), and so is peak commit for the gale flights (they ran without `--memory-report`).

**(B) Calm** (`renderer.flora.wind_strength=0.0`; the water bodies still wave on the world clock),
one flight a setting, the last frame captured.

| flight | GPU median | passes median | peak commit MiB | device MiB |
|---|---|---|---|---|
| off | 16.815 | 1.583 | 18,827.1 | 13,417 |
| clip | 16.800 | 1.612 | 18,865.5 | 13,417 |
| cut | 16.594 | 1.613 | 18,858.5 | 13,417 |

The captures at 3840 × 2160 (8,294,400 pixels, colour channels): `clip` against `off` differs at
402,638 pixels (4.854 %), 64,757 (0.781 %) by more than 2 codes in a channel, 0.0568 codes a channel
on average, 83 at most; `cut` against `off` at 676,101 (8.151 %), 283,022 (3.412 %), 0.2558, 116;
`cut` against `clip` at 674,149 (8.128 %), 261,547 (3.153 %), 0.2359, 122. No two captures are the
same bytes. `off` was flown once at calm, so the frame's own run-to-run difference there is not
measured (an `off` against `off` at calm is owed); for reference only, two `off` flights in the
gale, whose trees sway on the world clock, differ at 8.46 % of pixels, 3.12 % by more than 2 codes.
Device memory in use is the same in every flight of one wind; peak private commit is +38.4 MiB for
`clip` and +31.4 MiB for `cut` over `off`, one flight each, so its own spread is unknown.
