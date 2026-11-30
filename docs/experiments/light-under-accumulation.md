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
(`clip`) or takes this frame's sample alone (`cut`). It needs no word from the resolve, so it sees
every light that changes over a still surface, on both tiers: the sun's shadow from a moving
caster, a point light's, the bounce's change. What it cannot see: an edge slower than about a pixel
a frame, whose change the offsets could have made (it still follows over the blend's length), and
a swaying tree's own leaves, which are not rigid and are not asked (R194's ground is untouched). It
runs only on a frame where something that casts can move (a deformed-vertex pool, an instance the
host moved), so a scene where nothing can draws the same bytes, and costs 8 bytes a pixel kept
(66 MB at 3840 × 2160) while the switch is on, nothing while it is off.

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
place so the witness is gated on: the 32nd frame is **the same bytes** with `clip` as with `off`
(0 pixels differ), and both stand 0 codes rms from `mean` mode's converged frame over the 47
pixels of the shadow's edge (the ray-traced sun's edge on this flat ground is the same in every
offset's frame here). Neither tier's crowns are asked (a deformed instance is never witnessed).

## On the forest staging

The staging (`scene-staging.json`, its own `--ddc` and `--materials-b69`), standing
(`standing-path.json`), `renderer.flora.wind_strength=3.0`, 3840 × 2160, `--raster rt --shadows
rt`, the bounce with `renderer.gi.guide` and `renderer.gi.memory`, micromaps, the accumulation on,
the fires' lights on, `msvc-release`, 2026-11-29 23:05 to 23:24 local, the CPU 33 to 100 % others'
and other rows' flights in the card's line between ours (upper bounds). The frame passes (the
accumulation and the encode), median: main's copied-out build (b79's gated binaries) **1.563 ms**
(p99 1.610, the frame 17.08); this build with `light_follow=clip` **1.733** (p99 1.831, the frame
17.30), but that flight was this binary's first staging load and so is not a side of a pair. **Not
a figure**: the card's line stood four to seven deep, ten minutes and more a slot, and the
interleaved pairs (three of each) were not flown. What the one pair says is the order: about
0.17 ms at 4K in the pass, which is the nine extra loads and the store a pixel and the two 33 MB
buffers' traffic, so the witness is not free and stays off until the owner has walked it.
`light_follow=off` records nothing new (no buffer, no read) and draws main's frame.
