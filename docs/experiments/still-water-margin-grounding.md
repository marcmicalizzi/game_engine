# The margin of still shallow water: what mirrors, what thins, and the third look (W375)

(2026-12-21, roadmap W375. The grounding and the design are this page; the setting's value is written from it, built on MSVC with the cases that need no device green, and **not yet run on a card**. The tables marked owed are filled from the first run on the card.) W373 built two answers to which still water fades its top in from the waterline ([water](../subsystems/water.md#the-shore)), and the owner's blind series split them by the view: the fade the better looking down at the shelf, from far and in the mirror view, the whole top the better across the pool and toward the sun. The row asks for a third look: the mirror whole down to the last of the water at every angle, and what is under it thinning with depth. This page is what a real margin does, what the drawn one does at each value, and what the third value changes.

## What a real margin does

**The mirror goes by angle and index, never by depth.** The unpolarised reflectance of a level water surface is Fresnel's, a function of the angle of incidence and the refractive index alone; at normal incidence it is ((n − 1)/(n + 1))² (Mobley, *Ocean Optics Web Book*, "The level sea surface", page read, CC BY), which is 0.021 at n = 1.34 by this page's arithmetic. No depth stands in the equations. What the resolve draws is Schlick's form at n = 1.33, beside the exact one at 1.333 (this page's arithmetic):

| Angle from vertical | 0° | 30° | 45° | 60° | 70° | 75° | 80° | 85° |
|---|---|---|---|---|---|---|---|---|
| Fresnel | 0.020 | 0.021 | 0.028 | 0.060 | 0.134 | 0.212 | 0.348 | 0.584 |
| Schlick, as drawn | 0.020 | 0.020 | 0.022 | 0.051 | 0.141 | 0.239 | 0.398 | 0.641 |

So a viewer looking down sees one part in fifty of the sky in the margin and a viewer looking across sees a fifth to a half, over the same water. That is the split the series found, and no weight by distance to the shore follows it.

**What thins with depth is the light from under the surface.** Shallow-water reflectance models write it as two terms, the water's own scattered light rising to its deep value as 1 − exp(−(1/cos θ_sun + D_C/cos θ_view) k H), and the bed's light falling as (ρ/π) exp(−(1/cos θ_sun + D_B/cos θ_view) k H), with k the absorption plus the backscattering, H the depth and ρ the bed's albedo; the surface's reflection is a separate term with no H in it (the model of Lee and others, Applied Optics 37(27), 1998 and 38(18), 1999, read as printed in arXiv 2002.02298 and not at its source). Maritorena, Morel and Gentili (Limnology and Oceanography 39(7), 1994, abstract read) reach the same form from a mean diffuse attenuation, the bottom's albedo and the deep water's reflectance, checked by Monte Carlo and by spectra over a lagoon. Both terms are the resolve's own already: `water_volume` takes the bed's light down and up the refracted path by the body's absorption and scattering and adds what the path scatters ([water](../subsystems/water.md#translucent-by-volume)).

**How fast, in the pool the pictures show.** Its extinction is 0.919, 0.454 and 0.391 a metre in red, green and blue (`still_pool_pair_tests.cpp`'s absorption plus scattering). The bed's light left after the way down at a path of 1.25 depths and the way up at one (this page's arithmetic):

| Depth | 2 mm | 1 cm | 3 cm | 6 cm | 12 cm | 24 cm | 50 cm |
|---|---|---|---|---|---|---|---|
| Red | 0.996 | 0.980 | 0.940 | 0.883 | 0.780 | 0.609 | 0.356 |
| Green | 0.998 | 0.990 | 0.970 | 0.941 | 0.885 | 0.783 | 0.600 |
| Blue | 0.998 | 0.991 | 0.974 | 0.949 | 0.900 | 0.810 | 0.644 |

The bed is all there at the waterline and goes over decimetres, with no edge anywhere. Real inland waters span this and far past it: the diffuse attenuation of daylight measured at 206 stations in 26 lakes and reservoirs of Northeast China ran from 0.45 to 15.04 a metre, suspended matter the largest cause (Ma and others, Remote Sensing 8(11) 964, 2016, read, CC BY 4.0); pure water absorbs 0.009 a metre at 450 nm, 0.057 at 550 nm and 0.34 at 650 nm (Pope and Fry, Applied Optics 36(33), 8710–8723, 1997, not read at its source but as tabulated by the Oregon Medical Laser Center, whose table states no licence; context, and no number of the engine's). **Not found**: a table of fresh water's attenuation by wavelength at a small pond's clarity; the body's own coefficients stand, and this row moves none.

**The last millimetres.** Within a capillary length (2.7 mm) of the line the surface turns to meet the ground, and through a height of 2 l_c sin(ψ/2), ψ the turn ([the live waterline's page](live-waterline-grounding.md#where-a-real-waterline-lies)). On a bank of 1 in 8 that the water wets fully it is 0.34 mm; at a turn of 30° 1.4 mm; at a wall 3.8 mm. Over a bed rough at a millimetre or two a film thinner than the grains stands between them and mirrors nothing level ([the film's page](live-water-surface-grounding.md#1-why-a-wetted-surface-darkens-and-shines-and-when-a-film-becomes-water)). So the level mirror ends in the last **2 mm** of depth, which is what a live body's film is drawn by already (`water_live_film`: nothing at 0.1 mm, whole at 2 mm). On a bank of 1 in 8 that is 1.6 cm of ground. A meniscus is thicker than it only where the surface turns by more than 43°, at a stone's side or a wall, and is not drawn.

## What the fade does, read from the resolve

The row was written as though the fade weighed mirror and body alike. It does not, and the difference decides the design:

- **The body was never faded.** The share of the top, `top` in `water_pixel_volume`, reaches the light from under the water only through what the surface sends back (1 − F · top, two parts in a hundred looking down) and through W164's count of the top, which hands the same crossing to the film where the tier draws none. The absorption and the scattering go by the path's depth at every value. So "the body's weight by depth" is not a second weight to add: it is the exponentials above, and they were there.
- **The mirror was not removed but turned, in the volume tier**, which is what a scene draws unless its water is set low and what the pool of the series is. In the share the fade takes from the level top, W164 lays a film's mirror on the bed, at the bed's own normal. (The low tier, `water_pixel_low`, draws no film, so there the fade does take the reflection away.) A mirror tilted by the 7.1° of a 1 in 8 bank is another mirror: at 60° of view it returns 0.030 or 0.104 by whether the bank leans to the eye or away, where the level surface returns 0.051; at 80°, 0.19 or 0.78 against 0.40 (this page's arithmetic). So the margin's image breaks along the bed and the reflection of a tree stops at the band.

Measured in W373's run (2026-12-21, RTX 5090, 480 × 320, the pair's fixture; the reflection drawn alone, green, mean over the 10,230 and 45,660 interior pixels both arms draw as water; the line `still_pool_pair_tests.cpp`'s term-by-term cases print):

| | 0.25 m baked | 0.25 m live | 0.7 m baked | 0.7 m live |
|---|---|---|---|---|
| Reflection | 0.0604 | 0.0550 | 0.0647 | 0.0590 |
| In-scatter | 0.0060 | 0.0058 | 0.0115 | 0.0112 |
| The bed's light | 0.1052 | 0.1060 | 0.1126 | 0.1134 |

The faded pool reflects **a tenth more** light than the whole one, not less: the bed's film leans to the eye more than away over this fixture's view. In-scatter and bed agree to 3 % and 1 %. What the eye judged between the two looks is where the mirror image runs, not how bright the margin is.

## The third value, `mirror`

`renderer.water.shore_fade` `mirror` (3), the same specialization constant 373: **a still body's top is weighed by `water_live_film(depth)`**, nothing at 0.1 mm of water and whole at 2 mm, on a baked body and on a live one, whether or not the frame reads the live film; everything seen through it is untouched. It adds no word to the resolve's parameters and no bit to its specialization, and the default folds it away. An open sea's plane and a lifted body's sheet keep their own rules at every value, as under W373.

| Weight of the level mirror on a bank of 1 in 8, `shore_m` 2 | 2 mm | 1 cm | 3 cm | 12 cm | 24 cm |
|---|---|---|---|---|---|
| `baked` | 0.008 | 0.04 | 0.12 | 0.48 | 0.96 |
| `neither` | 0.07 | 0.33 | 1 | 1 | 1 |
| `mirror` | 1 | 1 | 1 | 1 | 1 |

**How the default is shown unchanged.** A constant is folded by the driver and not by slangc, so a module's bytes cannot show it. Measured on 2026-12-21 against the tree before the value: each of the nine resolve modules that carry the water branch is 604 bytes of SPIR-V larger, at every value (`visibility_resolve_water` 2,102,276 to 2,102,880, `visibility_resolve_rt_water_terrain_stochastic` 7,200,728 to 7,201,332), and the other twelve, `visibility_resolve_rt_water_sky` among them, are the size they were. What the default draws with stays the same by three things: its pipeline words carry no constant (the pair's case that needs no device), both new arms stand whole inside a test of the constant with nothing outside them, so nothing is left of them once it is folded, and the default's picture of `still-pool-pair` is the previous binary's byte for byte, which is owed to the card with the rest.

**What it can and cannot change, before a picture is taken.** Three things follow from the construction, and the first run holds them:

- On a **live** pool whose film the frame reads, `mirror` is the default's picture to the byte: the film's weight is what it draws by already.
- On a **baked** pool past 3 cm of depth `mirror` is `neither`; they part only in the last 3 cm, 24 cm of a 1 in 8 bank, where `neither` still draws a ring of the bed's film mirror.
- So a baked pool at `mirror` comes to the live pool's picture up to the waterline. The nearest thing already measured, the baked pool with a `shore_m` of 1 cm, stood 0.018 display codes from the live one on average and 1 at most at 0.25 m (0.025 and 1 at 0.7 m).

It is therefore the physical answer and near the whole-top look, and it does not by itself give back what the owner liked in the fade at the shelf, from far and in the mirror view: there the fade was breaking the image up, which still water does not do. The hard dark line at the shelf stands at every value, since it is the step from dry soil to wet bed: the scene's `wet_m` is 0. If the softness is wanted, its physical sources are the shore band (`wet_m`), a breeze's ripples and the bed's own relief, and each is a setting of the body and not of the fade.

**The alternative not taken**: a second weight that brings the volume in by depth, from the wet bed at the waterline to the whole column at some decimetres. The column already does that by its exponentials, so the weight would count the same water twice, and at 3 cm, where such a ramp would work hardest, the column has changed the bed's light by 3 to 6 %, which no one would see faded.

## Owed to the first run

The pair at `mirror` (`still_pool_pair_tests.cpp`): interior pixels, the largest channel's step in display codes, mean, largest and share past 8. The other rows are W373's run.

| | 0.25 m, whole | 0.25 m, reflection alone | 0.7 m, whole | 0.7 m, reflection alone |
|---|---|---|---|---|
| `baked` against live | 6.7, 21, 0.36 | 10.7, 35, 0.49 | 6.4, 32, 0.40 | 12.5, 52, 0.55 |
| `neither` against live | 0.35, 13, 0.011 | 0.57, 23, 0.027 | 0.27, 9, 0.0001 | 0.53, 19, 0.030 |
| `mirror` against live | owed | owed | owed | owed |

Owed too: the resolve's time at `mirror` beside `baked` and `neither` on the still pool pair. The film's mirror is a second reflection ray wherever the top is neither nothing nor whole, 2 m of bank at `baked` and 1.6 cm at `mirror`, so it should cost less than the default; that is an expectation and not a measurement.
