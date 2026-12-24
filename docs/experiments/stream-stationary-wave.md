# A stream's stationary wave against a flume's table (W387)

(2026-12-22, roadmap W387, found while reading W365's sources. **Built 2026-12-24, its cases without a device green; nothing here has run on a card or been looked at**; the engine's numbers below are arithmetic on its own formulas.) W172 draws waves standing over a baked stream's clasts ([water](../subsystems/water.md#the-surface-over-the-clasts)). Held to the one set of measured flows that was read, they are too short, and in most of those flows far too low. This page has the measurements, the two laws taken from them behind `renderer.water.channel_flume` (off), and which numbers are the engine's own.

## The flows

Dolcetti, Horoshenkov, Krynkin and Tait 2016, thirteen flows in a flume 12.6 m by 0.459 m over three layers of packed 25.4 mm spheres. H is the depth, U_s the **surface's** mean speed, F_s = U_s/√(gH), σ the standard deviation of the surface's height, k₀ the wavenumber of the wave that stands, in the authors' form for a sheared current. k₀σ is a product of two of their columns: **no slope was measured**. The last three columns are this page's: the engine's wavenumber over k₀, from the vertical's mean speed as it is drawn today and from the current below, both with the engine's surface at 7/6 of the mean; and the current's again where the mean is the flume's own, about U_s/1.325.

| Run | H, mm | U_s, m/s | F_s | σ, mm | k₀, rad/m | k₀σ | today | the switch | the switch, the flume's mean |
|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 1 | 42.2 | 0.19 | 0.30 | 0.05 | none | none | none | none | none |
| 2 | 72.9 | 0.35 | 0.41 | 0.40 | 89.7 | 0.036 | 1.35 | 1.055 | 1.43 |
| 3 | 101.0 | 0.41 | 0.41 | 0.50 | 63.6 | 0.032 | 1.31 | 1.050 | 1.39 |
| 4 | 42.2 | 0.30 | 0.47 | 0.25 | 131.5 | 0.033 | 1.42 | 1.048 | 1.55 |
| 5 | 101.3 | 0.49 | 0.49 | 1.79 | 45.1 | 0.081 | 1.26 | 1.019 | 1.33 |
| 6 | 43.0 | 0.34 | 0.52 | 0.49 | 99.7 | 0.049 | 1.30 | 1.015 | 1.39 |
| 7 | 73.1 | 0.46 | 0.54 | 1.21 | 52.4 | 0.063 | 1.24 | 0.999 | 1.31 |
| 8 | 40.5 | 0.36 | 0.57 | 0.34 | 89.5 | 0.030 | 1.26 | 0.990 | 1.34 |
| 9 | 43.4 | 0.40 | 0.61 | 0.46 | 72.6 | 0.033 | 1.21 | 0.966 | 1.28 |
| 10 | 99.0 | 0.60 | 0.61 | 2.03 | 31.4 | 0.064 | 1.19 | 0.963 | 1.25 |
| 11 | 72.4 | 0.54 | 0.64 | 1.17 | 39.4 | 0.046 | 1.18 | 0.947 | 1.24 |
| 12 | 43.1 | 0.43 | 0.66 | 0.57 | 63.8 | 0.036 | 1.18 | 0.935 | 1.24 |
| 13 | 73.2 | 0.58 | 0.68 | 1.10 | 34.8 | 0.038 | 1.15 | 0.922 | 1.21 |

## The length

**What the table says.** k₀H is 2.5 to 6.5: these waves are short against the depth, so they feel the water near the surface and not the column's mean. Put back through the uniform current's relation, the table's wavenumbers ask for 0.91 to 0.97 of U_s, 0.95 on average.

**What is drawn.** The relation, the response and the fade over the least phase speed are all solved with one current: 0.95 × 7/6 = 1.108 of the vertical's mean while F_s is under 0.68, the table's end, easing linearly in the Froude number to the mean itself at a mean Froude number of 0.8 (`water_channel_wave_speed`). Given the surface's speed the wave is within 9 % of the table in every run and within 1 % on average.

**The easing is the engine's own.** Past the table the wave grows long against the depth and does feel the whole column, which is W172's reason for the mean; and from 0.8 the standing waves' window takes the stream over, so a longer wave there would put this one's pole inside that window. The current rises with the mean everywhere, so no wave shortens as a stream quickens.

**The surface over the mean is still 7/6**, the rule every channel uses. The flume's own profiles make it 1.29 to 1.36, so a stream over a bed as rough as that, described by its mean, is still drawn with waves 0.65 to 0.83 of the measured length (the last column's inverse; today 0.52 to 0.67, and none in run 4). A factor that follows the bed's roughness would close it. The rule for one is known here from memory only, `SOURCE-OWED`, and is not taken.

## The height

**What the table says.** k₀σ averages 0.045, 0.030 to 0.081, with no trend in F_s. The shorter waves beside the standing one add 3 to 9 % by the companion paper's model of the spectrum (81 to 87 % of the variance at k₀), so the whole surface's rms slope is about **0.048**: derived, not measured, and it may be low, since the paper removes a trend from its records and does not say whether σ was taken before.

**W172's height cannot reach it.** A static bed is felt through the water as 1/cosh(kh). With the spheres taken as 6 mm of relief over 25.4 mm (an assumption), W365's reading put the flume's flows at rms slopes of 0.0002 to 0.020 from the flume's mean speeds; from the engine's 6/7 of U_s they are 0.001 to 0.043. The gap is widest where k₀H is largest, and no choice of relief closes it. **What does raise those waves is not known**: nothing read settles it, and this page does not name a cause.

**What is drawn.** The height is the larger of W172's and a floor of the flume's standing part (`water_channel_flume_height`). The larger and not the sum: the flume's surface was measured over a bed of its own, which the 0.048 already holds.

- **The standing part is 0.47 of the slope's variance**: the companion paper's 81 to 87 % are of the height's variance, which with the 3 to 9 % above is 0.68 to 0.81 of the slope's at k₀, 0.75 taken; and by its spread of directions 0.63 of that lies within 30° of straight up the flow. A wave at an angle to the flow does not stand, so only these are drawn standing. **Where to cut the angle is the engine's choice.** The floor's rms slope is 0.033, a peak of 0.047.
- **Where it stands**: the fade W172 has over the least phase speed, at the wave's own current, times a rise from F_s 0.30 to 0.41. Run 1 then has none and run 4 0.98 of it, as measured. No flow was measured between those two Froude numbers at a speed over the cut, so **the rise between them is the engine's own**.
- **Past the table** — over 10 cm of water, past F_s 0.68, over any other bed — the 0.048 is held, **the engine's own**.

**One variance.** What is left of 0.048² after the drawn wave goes to the lobe (`water_channel_flume_lobe`), and none where the bed's own wave is the steeper. It is folded as a slope variance, alpha² plus σ² (`water_roughness`), and so is the drawn wave's as distance takes it: near and far carry the same. W172's fold adds the faded wave's rms slope to the *roughness*, whose square is alpha: a riffle 0.10 m deep, of roughness 0.12 (a stream's default 0.08 and the rapids' 0.04), goes far away to 0.205, an alpha of 0.042, where its 0.085 as a variance makes the alpha 0.086 and the roughness 0.29. With the switch off that is as it was.

**Traded for the budget.** The moving half of the surface is in the lobe and not drawn moving: the real one shimmers, and the drawn pattern stands. That keeps the term at W172's two noise lookups a pixel.

## What changes, by arithmetic

A bed of 5 cm rms over 10 cm, W172's worked table's:

| reach | length today, with the switch | peak slope today, with the switch | rms slope left to the lobe |
|---|---|---|---|
| riffle, 0.10 m at 0.8 m/s | 0.47, 0.47 m | 0.120, 0.120 | none |
| slower riffle, 0.12 m at 0.67 m/s | 0.29, 0.35 m | 0.120, 0.120 | none |
| run, 0.25 m at 0.6 m/s | 0.23, 0.28 m | 0.010, 0.047 | 0.035 |
| deep run, 0.50 m at 1.0 m/s | 0.64, 0.79 m | 0.018, 0.047 | 0.035 |
| slow deep reach, 0.25 m at 0.47 m/s | 0.14, 0.17 m | 0.0006, 0.021 | 0.016 |
| pool, 0.6 m at 0.15 m/s | none | none | none |

So the runs lose their mirror; a riffle near by keeps its height, with a longer wave under a Froude number of 0.8, and is rougher far away; a pool does not change. The run's roughness at a stream's default 0.08, 0.13 with the rapids' part, becomes 0.20 near and 0.225 far (today 0.13 and 0.135).

## Where each number comes from

"Text" is the publisher's page read through a tool that answers questions about it, by W365's reader on 2026-12-22.

| Source | Terms | Read | Taken here |
|---|---|---|---|
| Dolcetti, Horoshenkov, Krynkin, Tait 2016, *Physics of Fluids* 28, 105105, [doi 10.1063/1.4964926](https://doi.org/10.1063/1.4964926) | CC BY 4.0 (its repository's record) | text; its velocity profile's and sheared relation's exact wording not read | the table; no wave under 0.23 m/s at the surface |
| Dolcetti, Krynkin 2017, *J. Acoust. Soc. Am.* 142, 3122, [doi 10.1121/1.5011183](https://doi.org/10.1121/1.5011183) | CC BY by the first reading of its page; a second saw only "open access" | text | the share at k₀ and the spread of directions, its authors' model and not a measured spectrum |
| Dolcetti, Krynkin, Horoshenkov 2017, *J. Acoust. Soc. Am.* 142, 3387, [doi 10.1121/1.5015990](https://doi.org/10.1121/1.5015990) | CC BY (its page) | text | that k₀σ is used as a characteristic slope (0.08 for run 5) |

**Owed a reading**, and nothing taken from them: Savelsberg and van de Water 2009 (the surface's gradient by laser); Horoshenkov and others 2013 and Nichols and others 2016 (gravel beds, which these spheres are not); Legleiter, Mobley and Overstreet 2017 (slopes against hydraulics); a rule for the surface's speed over a rough bed.

## What holds it

`channel_flume_tests.cpp` in `systems/water`: the length run by run, the wave and the lobe summing to the flume's variance, the riffle and the pool as they were, no step in the speed or the depth, the pipelines' word absent while the switch is off, and on a device the shader against its double mirror (the current to 1 part in 10⁵, the wavenumber to 1 in 10⁴, the height to 3 in 1000, the lobe's variance to 2 × 10⁻⁵) with the whole surface near and far. The five without a device are green (2026-12-24). The water resolve's modules each hold 5,004 bytes of SPIR-V more (3.1 to 8.4 MB) and the reflection's pass 3,344, behind the constant; every resolve module without water is the same bytes. **Owed**: the one on a device; the pair of pictures; the resolve's time with the switch on; and the owner's word, since no picture has been judged.
