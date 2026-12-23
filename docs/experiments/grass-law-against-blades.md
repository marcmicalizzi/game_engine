# The card's law against the near form's own blades (G329, 2026-12-23)

**Row** G329, its half without a graphics card. **What it asks**: the sward's card law
([G305](grass-sward.md#the-cards-law-g305)) shades a card as the mean of leaves of one inclination,
73 degrees, for a canopy of χ 0.5. With it on, the step from the near form to the cards at 25 m still
stands at up to 3 L\*. Do the law's leaves stand for the blades the near form draws, and if not, which
part of the step is theirs?

**What was done**: the strip of the G305 captures (sixteen patches at 25 m, an eye at 1.7 m,
1920 x 1080) rebuilt on the CPU, blade by blade: the engine's own load, its own cut, the wind's pose,
a picture, the sun's rays, and the resolve's shading in double precision. **Nothing here was run on a
graphics card**; the captured figures it is held against are G305's (RTX 5090, `msvc-debug`,
2026-12-23), and every other figure is from `linux-clang-debug`, printed the same by
`linux-gcc-release`. The cases are
`systems/renderer/tests/sward_blades_law_tests.cpp`, their lines begin `G329 |`.

## The answer

1. **The reconstruction holds.** All six captured near forms, three suns by rays and by maps, come
   back to about 0.04 L\*. What follows about the near form is a sum over the blades the captures drew.
2. **The law's leaves do not stand for them.** The blades the eye sees lie at 64 degrees in the mean,
   not 73, with a tenth of them under 30. The law is 2 to 5 % dark at a high sun, 18 to 19 % bright at
   a low sun behind the eye, and gives nothing at all with a low sun ahead, where the blades give a
   tenth of their light.
3. **The atlas is another part, and always darkens; 0.8 to 1.1 L\* by rays is unaccounted for.** Its
   covered texels are the blade's own albedo to 0.1 %; what a pixel at 25 m reads is 11 % darker by rays
   and 5 % by maps (read on 555 pixels where the capture kept 237), because the filter takes in the
   texels behind the blades, which hold a third of the albedo.
4. **The two cancel with a low sun behind the eye.** The +0.013 L\* measured there by maps is not a law
   that fits: it is a law too bright on an atlas too dark, with 0.3 L\* besides that is unaccounted for.
   A mend of either alone opens that step.

## The table

The sun's share alone, luminance, the blade's own material (albedo 0.055, 0.12, 0.035; roughness 0.7;
opaque) on both sides, law over blades:

| Sun | (a) every blade, none hiding another | (b) what the eye sees | (b) at four times the rows | (c) as (b), the sun stopped by other blades | (c) at four times the rows |
|---|---:|---:|---:|---:|---:|
| 60°, behind the eye | 0.938 | 0.952 | 0.980 | 1.024 | 1.053 |
| 10°, behind | 1.139 | 1.178 | 1.192 | 1.282 | 1.287 |
| 10°, ahead | 0.000 | 0.001 | 0.000 | 0.001 | 0.000 |

(a) weighs each triangle by its area toward the eye over its distance squared. (b) is a picture at
1920 x 1080, 894 pixels, one ray a pixel's centre as the engine draws it; the four times finer one
(14,110 pixels) says what of (b) is the sampling: 1 to 3 % behind the eye, and with the sun ahead a
third, 0.00191 against 0.00303, since that light is a few bright pixels. (c) asks a ray toward the sun
against every blade of the strip.

The blades themselves, weighted as in (b):

| Inclination of the shading normal, degrees | 0–10 | 10–20 | 20–30 | 30–40 | 40–50 | 50–60 | 60–70 | 70–80 | 80–90 | mean |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| what the eye sees | 0.006 | 0.028 | 0.072 | 0.054 | 0.048 | 0.111 | 0.209 | 0.243 | 0.230 | 63.9 |
| every blade, as (a) | 0.004 | 0.017 | 0.034 | 0.066 | 0.058 | 0.081 | 0.239 | 0.279 | 0.222 | 66.0 |

What would reproduce (b) at four times the rows (at the captures' own rows in brackets), and what the
published spread gives (`near_form_direct`) over the same finer (b):

| Sun | the one inclination | the χ | spread over blades at χ 0.5 | at 0.75 | at 1.0 |
|---|---:|---:|---:|---:|---:|
| 60°, behind | 67.1° (63.4°) | 0.57 (0.74) | 0.988 | 1.033 | 1.073 |
| 10°, behind | 58.7° (59.7°) | 1.12 (1.06) | 1.146 | 1.083 | 1.026 |
| 10°, ahead (noisy) | 30.9° (34.5°) | 1.25 (1.04) | 0.094 | 0.273 | 0.571 |

**No one inclination serves, and no one χ**: the high sun wants nearly the law's own 0.5, the low sun
behind the eye twice that, and with the sun ahead a χ of 1 still gives only 0.57 of the blades' light.
The sun-ahead fits rest on the few bright pixels above and are good to no more than their two figures'
distance.

**The step taken apart**, whole pixels in L\* (sun, ambient and the display's curve), law on:

| | blades | the law on the blade's albedo | with the atlas as filtered here | captured cards | captured blades |
|---|---:|---:|---:|---:|---:|
| rays, 60° behind | 24.50 | 23.87 | 22.83 | 21.82 | 24.48 |
| rays, 10° behind | 26.03 | 26.84 | 25.69 | 24.55 | 25.99 |
| rays, 10° ahead | 18.53 | 17.10 | 16.30 | 15.51 | 18.52 |
| maps, 60° behind | 24.12 | 23.04 | 22.56 | 22.27 | 24.09 |
| maps, 10° behind | 25.49 | 26.30 | 25.77 | 25.49 | 25.48 |
| maps, 10° ahead | 18.51 | 17.10 | 16.72 | 16.64 | 18.49 |

The law's own part of the step is the second column less the first, −0.63, +0.81 and −1.43 L\* by
rays; the atlas' the third less the second, −1.04, −1.15 and −0.80. The captured cards are a further
0.8 to 1.1 darker by rays and 0.1 to 0.3 by maps, which is not accounted for (below).

## The candidate causes

**The leaves' inclination: ruled in.** The blades are flatter than the law's leaves and widely
spread. With the sun ahead it is the whole of the sun's share: 99 % of that light is the specular lobe,
off the few blades flat enough to turn a face to a sun 10 degrees up on the far side, and leaves of 73
degrees have none. It is not the six azimuths the law takes its lobe at: round the whole turn the
lobe gives 2 % of the blades' light there. With a low sun behind the eye the steep leaves face the
sun too squarely. The table of G305 had this last row as "nothing against nothing" because it held
the law against χ 0.5; against the blades it is nothing against a tenth of the tone.

**What the eye sees of a blade: ruled out as a cause of its size.** The eye sees flatter parts
(63.9 against 66.0 degrees) and higher ones (53 mm above the ground against 45), and that moves the
sun's share by 4 % behind the eye and 8 % ahead (noisy), (a) against (b) at four times the rows. Neither the
interpolated normals (within 1 % of the triangles' own planes behind the eye) nor a preferred azimuth
(the same inclinations turned every way give 1.02 to 1.03 of (b)) adds to it. With the sun ahead both
of those last two are inside the sampling's noise.

**The lit share: ruled out by rays; by maps it is the ground's.** By the caster policy no light's ray
meets a sward, near form or card, so by rays every blade is lit: the captures agree with (b) and not with
(c). By the maps a sward is drawn into the first cascade alone and the strip reads the second, where only
the ground casts; the filter's footprint reaches it from a blade a few centimetres up. That takes 15,
8 and 3 % of the sun from the blades that face it (the 3 % noisy, 15 pixels), and gives the
captured near forms to 0.03 L\*. The cards lose 17, 7 and 7 %, so between the forms it is worth little. That blades would shade each other of
7 to 15 % of their light if they cast is true, and missing from both forms alike.

**The atlas' albedo: ruled in, its size by rays not settled.** Covered texels 0.0557, 0.1195, 0.0356
against the blade's 0.0550, 0.1200, 0.0350. Behind them the image holds 0.0195, 0.0434, 0.0130, and 7 %
of the atlas is covered, so every coarser level mixes the two. By the filter as Vulkan's note describes it
a pixel reads 0.891 of the blade's luminance by rays and 0.948 by maps, whose alpha test keeps only
pixels well inside a blade. **What is left by rays, 0.8 to 1.1 L\*, has the shape of the same cause**:
read three quarters of a level coarser, the three suns come to 21.93, 24.69 and 15.60, each within
0.14 L\* of its capture. That is one number fitted to three, and no proof: a driver's own anisotropic
filter was not reached here.

**The ambient: ruled in, small.** The law's is 0.94 of the blades' at every sun, from the same
steepness: flatter blades look more at the sky. It is −0.0014 of luminance, two thirds of the law's
shortfall at the high sun and a third to two fifths with the sun ahead (noisy).

## The two traps

- **The curve.** The scene names no sky, so there is no air, no exposure and no shoulder: a pixel is
  `x^(1/2.2)` in eight bits, and the measure decodes it by sRGB's curve before it averages. Each pixel
  is carried through both here, and compared as the captures were. The dither is left out. The ratios of
  the first table are of linear light and meet neither.
- **The ambient.** With no sky and the bounce off (the default) it is a hemisphere of two halves, a
  function of the normal alone, so the CPU has all of it.

## What the reconstruction rests on

- **Checks that are asserted.** The same summing fed the law's leaves gives the reference's own loop to
  1e-6 of itself and the closed form to 1e-6 of a leaf square to the sun; with the sun ahead the closed
  form is an f32 difference near nothing (4.7336e-07 against 4.7361e-07) and is held to no more. The cards'
  picture has 935 pixels where the captures had 904, inside 5 %. (c) never passes (b). The flight's arithmetic, fed this
  picture's own pixels as the resolve's views would hold them, gives back the ambient and the sun of the
  sums above to 1e-6; the normals view is the vertices' own, and 421 of the 894 pixels need it turned to
  the eye's side.
- **The 904 is the cards', not the near form's.** The comment in `sward_steps_tests.cpp` counts "a
  patch's card". The near form's own count was printed nowhere; here it is 894.
- **The near form of the captures is two levels.** `lod_px` 0.5 at 25 m is the DAG's hand-over from the
  blades (level 0) to the coarse ribbons (level 1): 5,140 and 3,060 triangles of the strip. The finest level
  alone gives the same ratios to 0.02 and the same L\* to 0.05.
- **The blades are bent.** The default wind leans the tips 12 degrees in the mean at the captures' world
  time of zero. No CPU function of that pose exists, so the case mirrors `deform.slang`'s `field_vertex`.
  At rest the ratios move by 0.02, and the low suns' L\* come out 0.16 and 0.49 too bright: the pose is
  part of the match.
- **Not reached**: the cards' count by maps, 237 captured against 555 here, so the alpha test on a
  graphics card keeps fewer pixels than this one and the cards' rows by maps are read on other pixels than
  the captures'. Read −2, −1, 0, 1 and 2 levels coarser the alpha test here keeps 214, 345, 555, 645 and
  575: a level nearly two finer would give the captures' count, where the colour by rays wants three
  quarters of one coarser. No one shift does both, and neither is shown to be the card's. The case's three
  other strips are left out; none stands before this one.

## The flight that would settle the rest

`sward blades: the flight that takes sun, shadow, ambient and albedo apart`, in the same file, is
written and **has never been run**; it is skipped unless asked for. For the three suns by rays and by maps
it prints, near form and cards under the law: the pixels, the linear picture's luminance, its ambient
(worked out from the captured normal and albedo) and what is left for the sun, the share the shadow query
lets through, and the albedo as sampled. Its first line says how many such lines to expect, 12 where the
device traces rays and 6 where it has the maps alone, and it fails when fewer were measured. It settles

- the atlas: the cards' albedo by rays, 0.89 of the blade's if the filter is as here, 0.80 if the rest
  of the step is its;
- the shadow: 1.000 by rays for both forms, 0.85, 0.93 and 0.97 (15 pixels, noisy) by maps for the near
  form;
- the law: the sun's share of the cards over the near form's, each over its own albedo, against the first
  table; and the cards' pixels by maps, 237 or not.

```
build/msvc-debug/systems/renderer/engine_renderer_tests.exe -tc="sward blades: the flight*" --no-skip
```
