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
the last frame's ids: the ground (the two terrain tiles under the eye, rigid) and everything else
(the sward's patches and the trees, deformed).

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
took almost nothing. Its test is that last frame's sample lies outside the least and greatest of
this frame's 3 × 3; the blades' shadows on the soil are stripes two to five pixels wide, so every
3 × 3 near them holds lit and shaded samples and a stripe moving over the ground is always
bracketed. On a 900 × 250 crop of the bare soil, 2.72 % of the pixels a frame halve or double their
light (0.59 % with the switches off), and the 3 × 3 test would take 9.7 % of those.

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
trails there is their sway (above). A pixel an edge straddled before the shadow moved has a spread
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

Age 0 is the old light's by design (the stray is pending). **About a fifth of the flipped pixels
are never taken**, and they carry what is left: they are pixels a stripe's edge crossed under the
accumulated renderer's offsets, so before the jump their own samples were of both lights (a spread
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
instance the host moved, are never asked and differ at none.
</content>
</invoke>

## On the meadow

The same meadow, flight and measure as above, flown with this branch's `engine-view`
(msvc-release, 2026-12-05 03:00 to 03:10, 26 to 32 GB free physical, other rows' builds on the CPU):
the accumulation with `light_moments=3`, without it, and the frames drawn fresh. **The witness took
almost nothing**: the last frame differs from the flight without it at 154,532 pixels, 289 of them
by more than 2 codes (at most 22), about what R272's `clip` changed there (145,030 and 109), and the
trail on the ground is the same to the hundredth, 21.5, 19.4, 14.4 and 10.0 codes at ages 1, 2, 4
and 8 over 38,238 pixels. The picture with it on draws as without it (the capture was opened).

**Nor did it with its test made as loose as it goes** (06:15 to 06:20): `light_moments=0.01`, and that with `light_margin=0.05`, left the ground's trail the same to the hundredth and differed from the flight without it at 177 and 112 pixels by over 2 codes. A threshold cannot be what stops it there, so the soil's pixels are not asked at all on this meadow: the frame's gate (a deformed-vertex pool or a moved instance), or one of the still-pixel tests (rigid, the same instance as last frame, within the motion match, never moved), fails for them. R272's witness, which shares the gate and the tests, changed as little (above), so the step-1 reading that its 3 × 3 is what stops it there is not shown either. Which test it is, is the next step (a frame's word per pixel saying which test refused it, flown on this meadow); it was not found tonight.

**What it costs.** Three interleaved pairs of 300 frames (`off`, `on`, `on`, `off`, `off`, `on`;
2026-12-05 03:10 to 03:43, other rows' builds and a test run on the CPU, so a bound and not a
cost): the frame passes' GPU median 0.809, 0.813 and 0.810 ms without, 0.835, 0.836 and 0.836 ms
with, about +0.025 ms at 3840 × 2160 on the RTX 5090; the frame's span did not resolve it (17.9 to
18.3 ms either way). The card drew 16 to 19 W through most of each flight, which was the scene's
load, so no watts are given for the frames. The census (`renderer.reconstruction.census`, which
alone costs 2.5 ms here) counted every pixel trusted on every frame, so the frame's names were not
what stopped it. Memory: the one buffer, 66 MB at 3840 × 2160, only while on.
