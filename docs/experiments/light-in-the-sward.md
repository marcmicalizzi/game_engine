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

<!-- filled from the runs below -->
</content>
</invoke>
