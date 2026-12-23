# Light spread round a bright source: the eye's and a lens's

Roadmap R473, 2026-12-23. How much of a bright source's light lands beside it, how that falls off with the angle, and which of the two scatterers, the eye or a lens, a picture on a display should stand for. Sources and arithmetic only: nothing on this page was built or run, and no cost is claimed. What the renderer does with it is [renderer.md, "Glare"](../subsystems/renderer.md#glare).

**The answer.** The picture stands for a **lens**: a surface scatter law with three measured constants, seven commercial lenses, in full text under an open licence. At twelve surfaces it moves **2.1 %** of the light, with the density falling as the angle to the −1.86. The eye's curve is **waiting**: both papers read that print its formula print a constant that cannot be right (below), and the standard itself was not read.

## The lens

Ritt, Schwarz and Eberle measured the light scattered by seven camera lenses (25 to 100 mm, five to seven elements) at 488, 515, 561 and 640 nm and fitted each with a surface scatter law. For a surface, with the angle Θ in radians from the unscattered ray:

`BSDF(Θ) = b0 · [1 + (Θ/l)²]^(s/2)`, `b0 = b · (100 l)^s`

`s` is the slope far from the source, `b` the scatter at 0.01 rad (as the far slope extends to it) and `l` the angle inside which it levels off. On the focal plane at `r` from the source's image the angle is `r/f`, and a lens of `N` surfaces (two an element) adds them.

| | s | b, 1/sr | l, mrad | N |
|---|---|---|---|---|
| Their generic set, 550 nm | −1.86 | 0.36 | 2.04 | |
| The seven, range | −2.24 to −1.79 | 0.32 to 0.48 | 1.31 to 5.75 | 10 to 14, median 12 |

- **Depends on** the glass and its polish, not the f-number: they measured from f/1.4 to f/22 and hold one set for each lens, the median of fits that still scatter between f-numbers (`s` by up to 0.73 between quartiles in one lens). It depends weakly on wavelength: `b` goes as `λ^-(4+s)` and `l` as `λ`.
- **Measured over** about 10 to 1023 pixels of a 5.5 µm sensor, which is to 3.2° at 100 mm and 12.7° at 25 mm. Farther out the law is extended, not measured.
- **Leaves out** aberrations, light far off the axis, ghosts between surfaces, the baffles and the sensor.
- **A sign.** The text as read prints the exponent of `b0` with the other sign. Their own figure settles it: `0.36 · (0.204)^-1.86` is 6.92, the `b0` they print.

**The share it scatters**, worked here (their integral came through garbled). Over the half space ahead one surface scatters `2π b0 l²/(s+2) · [(1 + 1/l²)^((s+2)/2) − 1]`, which for the generic set is 0.1785 %. A lens of `N` scatters `1 − (1 − that)^N`:

| N | 10 | 12 | 14 | the seven lenses, each with its own set |
|---|---|---|---|---|
| Scattered | 1.77 % | **2.12 %** | 2.47 % | 1.21, 1.34, 1.77, 2.02, 2.15, 2.41, 3.44 % |

**A second witness, of size only.** A test laboratory's documentation gives the veil over a black patch on a white chart, nine set-ups at f/8: 0.29 to 0.63 %, and one filter's removal lowered it from 0.453 to 0.348 %. The law with twelve surfaces, a white field from 1° to 20° round the patch, gives about 1.1 %. The same order, two to three times higher; it is not a confirmation, and says the default is more likely too strong than too weak. That measurement says nothing of the fall-off.

## The eye

The glare spread function of the eye is written as the equivalent veil over the illuminance at the eye, a steradian, with the angle θ in degrees, the age A and a pigment factor p (0 very dark, 0.5 brown, 1.0 blue-green, 1.2 blue, as McCann and Vonikakis give them from the 1999 report).

**What it depends on.** Age, by the fourth power of A/70 in the formula below; pigment, by p (neither paper read says from what angle it counts); and the person: the abstract of Vos (2003) says disability glare is light scattered in the eye and varies widely between people. A patent on measuring it says that beyond 1° the spread goes about as 1/θ².

**Over what range.** The CIE's 2002 summary names three forms: an age-adjusted one for 1° to 30°, a small-angle one for 0.1° to 30° and a general one for 0.1° to 100°. It prints no constants. McCann and Vonikakis print the 1999 formula, for 0.01° to 100°:

`[1 − 0.08 (A/70)⁴] · [9.2e6/(1+(θ/0.046)²)^1.5 + 1.5e5/(1+(θ/0.045)²)^1.5] + [1 + 1.6 (A/70)⁴] · {400/(1+(θ/0.1)²) + 3e-8 θ² + p [1300/(1+(θ/0.1)²)^1.5 + 0.8/(1+(θ/0.1)²)^0.5]} + 2.5e-3 p`

**The first 0.046 cannot be right.** A spread function gives back at most the light it was given, so its integral over the half space ahead is at most about 1. As printed it is **37.8** at 25 years and p 0.5, and 1.76 from past 1° alone. A second paper prints the same digits, so it is no slip of this reading. With a tenth of it the integral comes to 1.03, which suggests where the point belongs; that is arithmetic, not a source, and **no figure here or in the code rests on it**. Waiting: the 1999 and 2002 documents themselves, or a paper that prints the constants and closes.

## Which one a picture stands for

**The lens.** Three reasons.

1. **The viewer brings their own eye.** Whatever the display emits is scattered again in the eye that looks at it. Drawing the eye's veil for light the display can show counts it twice. Only for the light above the display's white is something missing, and how much depends on the display.
2. **The pictures are judged against photographs**, and a photograph has its lens's veil in it.
3. **The lens's curve is the one that is sourced whole**, with its constants, its range and what it leaves out.

An eye's curve is a second law behind the same setting, once its constants are read.

## What the first stage does with it

The finished linear picture is halved up to nine times, each image is weighed, and all are doubled back and added to what is left. **No threshold**: every pixel gives the same 2.1 %.

**The chain against the law.** Halving and doubling by the weights 1, 3, 3, 1 (eighths) spread a point over `sqrt((4^k − 1)/2)` pixels an axis at image `k`. Each image takes the share the law puts between the geometric means of its width and its neighbours'. Worked on the CPU for a 60° view of 2160 rows and seven images, a point in the middle of a picture, the mean of a ring over the law's:

| Ring, pixels | 2 | 3 | 4 | 6 | 8 | 12 | 16 | 24 | 32 | 48 | 64 | 96 | 128 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| Chain over law | 1.16 | 1.04 | 1.01 | 0.92 | 0.86 | 0.94 | 0.99 | 0.97 | 0.91 | 0.91 | 0.87 | 0.73 | 0.55 |

Within about 15 % from 3 pixels to 0.7 of the widest image's width (90 pixels there), falling away past it.

**That is one place of the point, and the place matters.** The images' grids stand still while the point moves across them. Worked again for eight places of it, a ring's mean between 3 and 48 pixels runs from 0.85 to 1.03 of the law, and 0.77 to 0.85 at 64. One pixel of the veil moves more than its ring: 2 to 64 pixels beside a point one pixel wide that crosses 64 pixels, its light changes by 22 to 32 % between its least and its most, and by up to 12 % in one pixel's step. A source several pixels wide averages much of that away. Whether the rest is seen as shimmer round a small moving lamp is for a flight to say.

**What it leaves at the source.** Light the law puts inside the first image's width, or past the last one's, is kept where it was. A 60° view gets 71 % of the scattered light placed at 2160 rows (nine images, to 15°) and 65 % at 1440 (eight images, to 12°), so 1.5 and 1.4 % of all light moves. The rest is mostly past the picture's reach, where a real lens would throw it off the sensor or over the whole of it.

**Total light is kept** by the weights, at odd sizes too: the same check summed to 1.000000 at every image. Light that would leave the picture folds back at its edge.

**Not in it**: ghosts and streaks; the diffraction core; colour (one wavelength for all three channels, so the veil has the source's own colour); the sun's true strength, since the linear picture stops at 65504.

## What was read

| Source | How far it was read | Terms | What it gave |
|---|---|---|---|
| Ritt, Schwarz, Eberle, "Estimation of Lens Stray Light with Regard to the Incapacitation of Imaging Sensors", *Sensors* 2020, 20(21), 6308, [doi:10.3390/s20216308](https://doi.org/10.3390/s20216308) | Through the fetch tool, the full text, its tables and its appendix in four passes | CC BY 4.0 | The law, both sets of constants, the ranges and what is left out |
| A test laboratory's documentation page on veiling glare (not named here) | Through the fetch tool, whole | No notice on the page as read | The nine set-ups and the filter; ISO 9358 and 18844 named, not read |
| Talvala, Adams, Horowitz, Levoy, "Veiling Glare in High Dynamic Range Imaging" (2007) | The project page's abstract; **the paper not read** (PDF) | None stated | Glare is many scatterings in optics, body and sensor. Its measured spread functions are waiting |
| McCann, Vonikakis, "Calculating Retinal Contrast from Scene Content: A Program", *Frontiers in Psychology* 8:2079 (2018) | Through the fetch tool, the text and its XML | CC BY | The eye's formula as printed above |
| Ávila and others, *Journal of Imaging* 2024, 10(4), 89 | Through the fetch tool, whole; brackets garbled | CC BY 4.0 | The same digits |
| CIE 135 (1999) and CIE 146:2002 | **Not read**; the publisher's summary of the second | CIE copyright; nothing copied | The three forms' ranges |
| Vos, "On the cause of disability glare" (2003), *Clinical and Experimental Optometry* 86(6) | The abstract, in its institute's repository | None stated | The cause and the spread between people |
| US patent 7,673,991 B2 | Through the fetch tool, whole | A patent's text | About 1/θ² beyond 1° |
