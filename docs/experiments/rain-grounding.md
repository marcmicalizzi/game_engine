# Rain as measured: the drops, their fall and the streak a shutter sees

2026-12-23, roadmap W407 (rain and snow that fall), its first stage. What is known about the drops of a rain, read before the rain was written, and the figures the engine's rain takes from it ([precipitation](../subsystems/precipitation.md)). Nothing here was measured by the project and nothing was run: the tables marked *derived* are arithmetic over the published relations, and the relations are cited with how much of each source was read. A figure no opened source gave is marked **waiting**.

## The drops by rain rate

**The size distribution** (Marshall and Palmer 1948, as restated by two later papers, both read; the paper itself did not open as text):

    N(D) = N₀ e^(−Λ D),   N₀ = 8000 m⁻³ mm⁻¹,   Λ = 4.1 R^(−0.21) mm⁻¹

with D the drop's diameter in millimetres and R the rain rate in millimetres an hour (de Villiers et al. 2021 vary R from 0.1 to 100 mm/h in it, which is its unit; the 2021 sampling study gives the same two constants). It is an average over many rains. Two of its limits are on record:

- **It has too many small drops.** The sampling study uses a gamma form instead where drops under 1 mm matter, and says its instrument's spectra fit a shape between 1 and 2 where Marshall and Palmer's is 0. The small drops carry little of the water; they carry much of the count.
- **A real rain is not steady at one rate, nor are its arrivals strictly Poisson**: the Tanzanian measurements classed 28.3 % of their patches as Poisson, mostly light stratiform rain.

**From it, derived** (the closed forms: the count above d is N₀/Λ e^(−Λd); the median volume diameter 3.67/Λ; the water π/6 N₀ 6/Λ⁴):

| R, mm/h | Λ, /mm | drops over 0.5 mm, /m³ | over 1 mm | over 2 mm | median volume diameter, mm | water, g/m³ |
|---|---|---|---|---|---|---|
| 1 | 4.10 | 251 | 32 | 0.5 | 0.90 | 0.09 |
| 2.5 | 3.38 | 436 | 80 | 2.7 | 1.09 | 0.19 |
| 5 | 2.92 | 634 | 147 | 7.9 | 1.26 | 0.34 |
| 10 | 2.53 | 894 | 253 | 20 | 1.45 | 0.62 |
| 25 | 2.09 | 1,352 | 477 | 59 | 1.76 | 1.33 |
| 50 | 1.80 | 1,801 | 731 | 121 | 2.04 | 2.38 |
| 100 | 1.56 | 2,354 | 1,080 | 227 | 2.36 | 4.26 |

0.5 mm is where the American weather service's glossary puts rain's drops against drizzle's (over 0.02 inch).

**The names of the rates.** The same glossary: light up to 2.5 mm/h, moderate 2.8 to 7.6, heavy over 7.6. The engine takes a rate and no name.

## The fall speed by drop size

    v(D) = 9.65 − 10.3 e^(−0.6 D)  m/s,  D in mm

Atlas, Srivastava and Sekhon 1973's fit to the laboratory measurements of Gunn and Kinzer 1949, as two open papers state it and use it (Beijing 2019, mountain terrain 2023, both read). Neither original was opened. It is negative under 0.11 mm and is not used under 0.5 mm here.

| D, mm | the fit, m/s | measured in natural rain (Bringi et al. 2018, read) |
|---|---|---|
| 0.5 | 2.02 | 2 ± 0.62 (Huntsville); 1.8 ± 0.65 (Greeley, 1.4 km up) |
| 0.7 | 2.88 | 2.6 ± 0.6 |
| 1 | 4.00 | 3.88 ± 0.44; 3.8 ± 0.6 |
| 1.5 | 5.46 | 5.4 ± 0.4 |
| 2 | 6.55 | |
| 3 | 7.95 | |
| 4 | 8.72 | |
| 5 | 9.14 | |

In strong turbulence the same paper's drops of 1.3 and 2 mm fell 25 to 30 % slower than the still-air speed. The engine does not draw that.

**The two relations agree with each other**, *derived*: the rate summed from the distribution with this fall speed, 3.6 × 10⁶ ∫ (π/6) D³ v N dD, is 1.18, 2.97, 5.90, 11.6, 28.2, 54.6 and 104.7 mm/h for the seven rates above, so 5 to 19 % over what was asked. The engine takes the published constants as they stand and does not correct the count.

**The lean.** A drop that has taken up the wind crosses it at the wind's speed as it falls at its own, so its path leans by w / v: at 5 m/s of wind a 1 mm drop leans 51° and a 3 mm drop 32°, *derived*. The measured time a drop takes to follow a gust is **waiting**.

**Snow's fall speed is owed to the snow stage** and was not looked for. [Clouds](clouds-grounding.md) owes the same.

## The streak

**A shutter's.** A drop moves v T in an exposure of T seconds, and the light at a point its shadow crosses is the drop's for the time it covers it and the background's for the rest. The published imaging model (Garg and Nayar, through Tremblay et al. 2020, read) says the same: a streak's opacity goes as the time the drop spends on a pixel over the exposure. *Derived*, for a round drop, averaged over the streak's width, D / (v T) times π/4, which keeps the drop's own area:

| D, mm | streak at 1/250 s | at 1/60 s | opacity at 1/60 s |
|---|---|---|---|
| 0.5 | 8 mm | 34 mm | 0.012 |
| 1 | 16 mm | 67 mm | 0.012 |
| 1.5 | 22 mm | 91 mm | 0.013 |
| 2 | 26 mm | 109 mm | 0.014 |
| 3 | 32 mm | 133 mm | 0.018 |
| 4 | 35 mm | 145 mm | 0.022 |
| 5 | 37 mm | 152 mm | 0.026 |

**A streak at 1/60 s is a hundredth of its background replaced.** That is why rain shows against a dark wood and by a lamp and hardly shows against a grey sky, and why an exposure is a thing to state: at 1/250 s the same drop is a dash four times as short and four times as strong.

**An eye's.** Light is summed over a critical duration (Bloch's law), about 110 ms in dim light and about 40 ms in bright light: the authors' model of light adaptation (*PLOS ONE* 2019, 0220358, read in the part a fetch returned; the values are their model's, not a new measurement). A 1 mm drop falls 0.16 m in 40 ms and 0.44 m in 110 ms, *derived*. A display adds its own: a streak drawn for 1/60 s on a 60 Hz screen joins the next frame's in the eye, which is why the default exposure is the frame time of a 60 Hz screen and not the eye's 40 ms. That choice is the project's and no source's.

## What a drop shows

From the rendering study that restates Garg and Nayar (read; the original report came back as binary and is unread):

- a drop sees about **165°** of the world behind it, where a camera sees 70 to 100;
- **94 %** of its light is refracted from that field, and **6 %** is reflected from the whole environment.

So a drop is close to the mean of what lies ahead of the eye past it, and brighter than a dark background and darker than a bright sky. **A phase function from the two figures alone**, *derived*: 0.94 spread evenly over the cone of half angle 82.5° about the direction the light travels, and 0.06 over the sphere, 0.177 per steradian inside the cone and 0.0048 outside. The working: the cone is 2π (1 − cos 82.5°) = 5.4631 sr, so its share is 0.94 / 5.4631 = 0.17206; the sphere's is 0.06 / 4π = 0.00477; inside, both, 0.17684. Over the sphere that is 0.17684 × 5.4631 + 0.00477 × (4π − 5.4631) = **1**, as it must be: a drop sends on what it takes. The shader first added the 0.00477 to the 0.17684, which already had it: 0.18161 inside and **1.026** over the sphere, so the sun and lamps on a drop were 2.6 % too bright. `rain_model_tests.cpp` holds the sum. The true lobe is narrower inside its cone. The asymmetry of a millimetre sphere of water with its diffraction taken out is **waiting**: no opened page gave it.

## The rain that is not seen drop by drop

*Derived*, the drops' own shadows: (π/4) ∫ D² N dD = (π/2) N₀ / Λ³, per kilometre with N₀ and Λ in their units times 10⁻³:

| R, mm/h | drops' shadows, /km | twice that | the published fit 0.312 R^0.67 |
|---|---|---|---|
| 1 | 0.18 | 0.36 | 0.31 |
| 2.5 | 0.32 | 0.65 | 0.58 |
| 10 | 0.78 | 1.55 | 1.46 |
| 50 | 2.14 | 4.29 | 4.29 |
| 100 | 3.32 | 6.65 | 6.83 |

The fit is the one the rendering study uses, taken by it from an earlier work that was not opened here (it prints no unit; kilometres is the one that fits). **Large spheres take twice their shadow out of a beam** (the scattering paper read here: Q → 2, half of it diffraction), so the fit and the distribution agree within 17 % over the whole range with no constant chosen here. The engine uses **once** the shadow: the diffracted half goes ahead within about λ/D, 0.03° for 1 mm, a pixel or so of a 4K frame, and never leaves the picture.

## What the engine takes

| Quantity | Value | From |
|---|---|---|
| N₀, Λ | 8000 m⁻³ mm⁻¹, 4.1 R^(−0.21) mm⁻¹ | the two 2021 papers |
| v(D) | 9.65 − 10.3 e^(−0.6D) m/s | the 2019 and 2023 papers |
| smallest drop | 0.5 mm | the glossary |
| largest drop | 6 mm | the sampling study's cap, for breakup |
| exposure | 1/60 s, the scene's to state | the project's choice |
| opacity | (π/4) D / (v T), at most 1 | derived |
| what a drop shows | 0.94 of a 165° field ahead, 0.06 of everything | the rendering study |
| extinction of the undrawn drops | once their shadow | derived; the factor 2 from the scattering paper |

**No source gives these, and they are the project's choices**: no drop is drawn nearer than 0.3 m, a cover counts from 0.25 m over the drop, the rain is 2 km deep against the sky, a level fills three quarters of its cells and holds eight sizes, and a scene may ask for 0 to 200 mm/h and an exposure of 0.0005 to 0.1 s.

## Waiting

- Marshall and Palmer 1948, Gunn and Kinzer 1949, Atlas et al. 1973 and Garg and Nayar's papers themselves: known here through the papers that use them.
- The asymmetry parameter of a raindrop in visible light without its diffraction peak.
- How fast a drop follows a gust.
- What falls below a crown in rain (throughfall and its larger drops), which decides how wet a wood's floor is.
- Snow's fall speed, sizes and count.

## Sources

| Source | Read | Terms, as stated | Used for |
|---|---|---|---|
| de Villiers et al. 2021, *Atmos. Meas. Tech.* 14, 5607 | the article's page, all but its last eighth | CC BY 4.0 | N₀, Λ and R's unit; arrivals and Poisson |
| Rees and Garrett 2021, *Atmos. Meas. Tech.* 14, 7681 (disdrometer sampling against a rate's precision) | the article's page | CC BY 4.0 | N₀, Λ; the 6 mm cap; the small drops |
| Ma, Ni, Chandra, Tian and Chen 2019, *Hydrol. Earth Syst. Sci.* 23, 4153 (Beijing's drop spectra) | the article's page; its tables are pictures and unread | CC BY 4.0 | the fall speed fit; the rate's integral |
| Mao, Zhang and Kou 2023, *Hydrol. Earth Syst. Sci.* 27, 3895 (drop spectra in mountain terrain) | the article's page | CC BY 4.0 | the same fit |
| Bringi, Thurai and Baumgardner 2018, *Atmos. Meas. Tech.* 11, 1377 | the article's page | CC BY 4.0 | measured fall speeds |
| Tremblay et al. 2020, arXiv 2009.03683 (rain rendering for evaluating robustness) | the preprint's page, all but its last eighth | arXiv's non-exclusive licence: figures cited, no text or code taken | the 165° field, 94 and 6 %, the opacity's rule, the extinction fit |
| Rider, Henning and Stockman 2019, *PLOS ONE*, 0220358 (a model of light adaptation) | the first two thirds of the page | CC BY | the critical durations |
| Louedec and Urban 2012, arXiv 1211.0878 (light scattering on non-absorbing spheres) | the preprint's page | arXiv's non-exclusive licence: a fact cited | extinction efficiency 2 |
| NOAA JetStream glossary, "R" | the page | a United States agency's page | the 0.5 mm limit; light, moderate, heavy |

What was asked for and did not open: the American Meteorological Society's glossary refused the request, a medical archive's copy of a review of Bloch's law answered with a browser check, and three PDFs came back as binary. None was tried another way. No figure on this page is known only from a search result's excerpt: each is from a page in the table, or derived from those.
