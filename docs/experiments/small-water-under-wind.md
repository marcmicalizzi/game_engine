# Small still water under a scene's wind (W221)

Roadmap W221 (2026-12-11; the Toronto proof of concept's gap G-T72: a reflecting pool, a pond and fountain basins drawn as flat mirrors). Read and derived, nothing built or run. The page holds three things: **what the engine draws on a pool, a pond and a basin today**, read from the code at `5290759e5` (what an author writes for it is [game-authoring](../game-authoring.md#water-a-scenes-wind-moves); the rule is [water](../subsystems/water.md#the-scenes-wind)); **the literature on the short ripples and cat's paws a light wind raises on water a few metres across**, with each source's reading and licence; and **the model those give within the frame budget**, proposed as roadmap W338.

It builds on three pages and does not repeat them: [fetch-limited-waves](fetch-limited-waves.md) (W153: the fetch laws' range, Kahma and Donelan's onset, the Beaufort table, the swash's onset of 1.5 m/s), [live-water-surface-grounding](live-water-surface-grounding.md#2-the-ripples-a-wind-raises-on-small-water) (R271's §2: the capillary-gravity relation, the tanks at short fetch, Cox and Munk's slopes, and the shared ripple function it left to this row) and [wind](wind.md) (W136: the log profile, Kaimal's gusts, the gust factor, the sea's growth by duration).

## What a pool, a pond and a basin get today

Read from the tree at `5290759e5`; the file and line are this tree's.

| Question | The code's answer | Where |
|---|---|---|
| Which wind a body takes | A body with `wind_follow` (the default) in a scene whose `sky.wind` is present takes **the scene's** speed and direction at the sky's time 0, open or closed, in place of the ground's and its own `wind_m_s`; otherwise a closed body takes its own `wind_m_s` (the ground's wind turns its waves, it does not set their speed) | `systems/renderer/src/scene_water.cpp` 226 to 244, `shading_of` 60 to 68 |
| Over what fetch | A closed body: the longest reach of its own water along the wind on its depth map, no longer than `fetch_km` (default 100 km) | `scene_water.cpp` 133 to 149, 246 to 249 |
| What it draws with a wind | Sixteen bands of the JONSWAP spectrum over that fetch, [0.5, 4] of the peak frequency, each a band of short-crested waves; **every band's wavenumber is gravity's**, k = ω² / g, and **any wind over 0 makes a table**: no onset | `domain/gfx/include/domain/gfx/water_spectrum.h` 376 to 418 (380 the only test, 397 the wavenumber) |
| With no wind, or a calm scene wind | No table: **the block's four sines** at `wave_amplitude_m` (default 2 cm) and `wave_length_m` (2.5 m). `sky.wind` with a speed of 0 is a fixed wind of 0, which a following body takes, so it draws the sines too | `scene_wind.cpp` 112; `scene_water.cpp` 231, 300 |
| Its shore | A swash only over 1.5 m/s (`k_swash_wind_onset_m_s`); foam only where a wave of 2 cm or more breaks | `domain/gfx/include/domain/gfx/water_swash.h` 70, 724; [water](../subsystems/water.md#what-feeds-the-train) |
| Gusts | A body reads the **live** wind's forced gust (`wind_live_speed`: the mean times 1 + level (G − 1)), the whole body at once, stepped by the sea's growth law; **Kaimal's turbulence, which the trees sway in, never reaches the water** | `domain/gfx/include/domain/gfx/wind.h` 386 to 390; `scene_wind.cpp` 350 to 385 |
| Which bodies answer a wind raised later | Only a body that drew a table at load (the hand wind, the live wind, a game's `wind_set`, the wind field): a body loaded at calm draws its sines all session | `scene_wind.cpp` 650 to 711 (`water_wave_entries_`) |
| The lee (`sky.wind.field`) | Each body's whole surface takes one wind: the root mean square of its area's response over its mesh's grid square, 1 m above it, times the free wind, as a live wind of its own. Under 1 m/s the sea step raises nothing and what was there leaves as swell | `systems/renderer/src/wind_places.cpp` 963 to 985; `wind.h` 394 to 395 |
| A pool in a block's cavity | **Not calmer**: the field's cavity floor blows back at about the free wind (the wind street's lee pool reads 1.05 of the open wind, reversed), so the pool takes a new sea from the other side. The case is committed `may_fail`; W230 holds the profile to its source | `systems/water/tests/wind_street_tests.cpp` 126 to 147 |

**What that gives a city** at the Toronto scene's 4.2 m/s, by JONSWAP's laws (H = 1.6 × 10⁻³ U √(F/g), ω_p = 22 (g²/U F)^(1/3); this page's arithmetic; the engine's own height is the spectrum's at its development's shape, the same order):

| Body (its fetch along the wind) | g F / U² | Significant height | Peak period | Peak wavelength (gravity's) | Its shortest band (at 4 ω_p) |
|---|---|---|---|---|---|
| A fountain basin, 3 m | 1.7 | 3.7 mm | 0.15 s | 3.3 cm | 2 mm |
| A pond, 10 m | 5.6 | 6.8 mm | 0.22 s | 7.3 cm | 4.6 mm |
| A reflecting pool, 40 m | 22 | 1.4 cm | 0.34 s | 18 cm | 1.2 cm |

The proof of concept's load reported 1.4 and 1.8 cm at 0.33 and 0.39 s for its two basins (GAPS.md, G-T72), the third row's order. **So a basin, a pond and a pool all move today under a scene wind**, which is what G-T72 closed on; what follows is what they do not do.

## The gap

1. **A wind that raises no waves on real water draws ripples here.** The table has no onset. At 0.5 m/s over a 4 m pool the laws give 0.5 mm at a 1 cm peak, an rms slope of the order of 0.1 (derived: k_p a with a = H / 4), as steep as Cox and Munk's open sea at a few metres a second; the sea step's 1 m/s floor reaches only a body under a live wind or a field. Real water under that wind is a mirror with micron wrinkles (below).
2. **Half the bands of a basin's table are capillary ripples drawn at gravity's speed.** Under 1.7 cm the phase speed is surface tension's (below): a 5 mm band crawls at 0.09 m/s where water carries it at 0.31.
3. **No cat's paws.** A light wind's visible structure on small water is its gusts: dark patches of ripples that run with the wind over glass. The water reads no turbulence ([gfx](../subsystems/gfx.md#what-the-live-wind-does-not-do) says so for the open sea's bands; on a basin the bands are short enough to answer, and still nothing drives them).
4. **No lee inside a body**, and a cavity's lee is not calm yet (W230). One wind for the whole body is right for a fountain basin and wrong for a 40 m pool half in a podium's shelter.

## The literature

### Glass, and the wrinkles under it

**Below the onset of waves a water surface is not still but carries wrinkles of microns.** Perrard, Lozano-Durán, Rabaud, Benzaquen and Moisy (2019, *J. Fluid Mech.* 873, "Turbulent windprint on a liquid surface"; read through arXiv 1809.07387's abstract and its HTML rendering, under arXiv's non-exclusive distribution licence; numbers taken as facts, no text copied): over liquids from water's viscosity to 600 times it, at winds of 1 to 10 m/s, the surface below the wave threshold carries a random field of wrinkles, the wakes of the turbulent pressure and shear fluctuations, **1 to 10 µm rms**, their mean square amplitude growing as u*³ / ν (u* ≈ 0.05 U in their tunnel), with shear-stress patches elongated along the wind; regular waves start when the wrinkles reach a fraction of the air's viscous sublayer. Paquier, Moisy and Rabaud (2015, *Phys. Fluids* 27; read: arXiv 1509.05467's abstract, the same licence), on a viscous liquid: the wrinkles' amplitude grows about linearly with the wind and does not depend on fetch, and above a threshold quasi-parallel waves across the wind grow much faster. **For the eye** a slope of a few microns over centimetres (10⁻⁴) is nothing: under the onset small water is a mirror, Beaufort 0's description.

### The onset

Kahma and Donelan (1988; read: the abstract on cambridge.org, © Cambridge University Press) put the first growth at an air friction velocity near 2 cm/s, the waves readily visible appreciably higher by a margin the water's temperature sets ([fetch-limited-waves](fetch-limited-waves.md#the-published-relations-and-how-far-they-reach) has the rest). **What that is at 10 m** (derived here): over aerodynamically smooth water z₀ = 0.11 ν_air / u* (the smooth-flow roughness, from memory: to be read before a number is pinned on it), 8 × 10⁻⁵ m at u* = 2 cm/s, so U₁₀ = (u* / κ) ln(10 / z₀) ≈ **0.6 m/s**. Heiler and Kahma (EGU General Assembly 2015, "Moving fetch and cat's paws on calm sea surface"; **read only through a search result's summary**: the abstract's PDF could not be read as text) model the patches with a critical wind for visible waves that is largely independent of fetch, and compare with the open sea. Donelan and Plant (2009; R271's reading) found the threshold moves with temperature and current and not with a doubling of fetch. The commonly observed first visible ripples on a calm sea are at about 1 m/s (a search result's quotation of a later paper's introduction, not read in its text). **The range for the onset at 10 m: 0.6 m/s (inception, derived) to 1.5 m/s (the top of Beaufort 1, where the engine's swash starts).**

### The capillary-gravity range

ω² = g k + (σ/ρ) k³, σ = 0.072 N/m, ρ = 1000 kg/m³ (R271's reading of the Wikipedia article "Capillary wave", CC BY-SA 4.0; the relation is textbook). The phase speed √(g/k + σk/ρ) against gravity's √(g/k), this page's arithmetic:

| Wavelength | Phase speed | Gravity's | Gravity's error |
|---|---|---|---|
| 17 cm | 0.52 m/s | 0.52 m/s | 0.5 % slow |
| 7 cm | 0.34 m/s | 0.33 m/s | 3 % slow |
| 3.3 cm | 0.26 m/s | 0.23 m/s | 11 % slow |
| 1.7 cm | 0.23 m/s (the minimum) | 0.16 m/s | 29 % slow |
| 5 mm | 0.31 m/s | 0.09 m/s | 72 % slow |

Under 1.7 cm the group runs ahead of the crests (c_g / c = (1 + 3B) / (2 (1 + B)), B = σk² / ρg, which is ½ for gravity and 3/2 for capillarity). The basin's table above has half its bands under 1.7 cm.

### Growth at a basin's fetch

JONSWAP's laws are fitted at g F / U² of about 3 × 10² to 10⁴; a basin's is 1 to 20, so the table's heights are extrapolations ([fetch-limited-waves](fetch-limited-waves.md#the-published-relations-and-how-far-they-reach)), and the tanks at 5 to 80 m scatter about them with Toba's 3/2 law holding ([live-water-surface-grounding](live-water-surface-grounding.md#2-the-ripples-a-wind-raises-on-small-water)). Under 4 to 5 cm the tanks' waves are damped by viscosity at short fetch (Caulliez, R271's excerpt). This page adds no source on growth: what matters for a basin is not its height, millimetres either way, but its slope and where it stands, which the next three parts are about.

### Gusts and cat's paws

**What a cat's paw is.** A patch of ripples a gust raises on glass, darker because steep capillary slopes reflect the sky's darker parts and scatter the glare; sailors read them as the gusts' map (LibreTexts' *Oceanography 101* page "Cat's Paws", read through a search result's summary, CC BY-NC-SA: **no number taken from it**). Their size and life are anecdotal in what was found: a few metres across, a few seconds (a newspaper's weather column, read through a search result; not used as a measurement). Dorman (1971, MIT and Woods Hole doctoral thesis, "The relationship between microscales and wind-wave spectral development", **read only through a search result's summary**; the repository refused the fetch, HTTP 403): over the sea, cat's paws are bursts of intense turbulent stress separated by quiescent intervals, the stress differing by more than three orders of magnitude between the two, and much of the air-sea momentum flux goes into high-frequency waves in such events. Caulliez, Ricci and Dupont (1998, *Phys. Fluids* 10, 757; the abstract as a search result quoted it): the first visible ripples appear as **V-shaped streaks aligned with the wind**, marking localized turbulent zones.

**The gusts themselves are already grounded** ([wind](wind.md#the-wind-near-the-ground)): Kaimal's spectrum with L = 8.1 × 0.7 z (56.7 m at 10 m; **11 m at the 2 m a pool's wind is felt at**, the same formula's arithmetic), the intensity 1 / ln(z / z₀) (0.17 over grassland, 0.33 to 0.43 over a town at 10 m), the three-second gust 1.46 to 1.89 of the mean, carried down the wind at the mean speed (Taylor). **What follows for a basin** (derived): with a mean under the onset and a gust factor near 1.9 in a city, the gusts pass it while the mean does not, so a city's light air is glass crossed by patches, which is exactly the regime of cat's paws; over 3 m/s every gust and every lull is over the onset, the surface is rough throughout, and the gusts show only as darker and lighter roughness.

### How fast ripples come and go

A ripple's amplitude decays as exp(−2 ν k² t) on clean deep water in the weak-damping limit (Lamb's result, read through search results quoting it, among them Deike, Berhanu and Falcon 2012, arXiv 1207.3228, on capillary wave turbulence's decay, which also reports that a surface film makes the damping much stronger, scaling as ν^½ rather than ν). With ν = 1.0 × 10⁻⁶ m²/s (water near 20 °C; about 1.3 × 10⁻⁶ at 10 °C, from memory):

| Wavelength | Amplitude's e-folding time, clean |
|---|---|
| 5 mm | 0.32 s |
| 1.7 cm | 3.7 s |
| 3.3 cm | 14 s |
| 10 cm | 2 min |

So a cat's paw's capillaries follow its gust within a fraction of a second and die in seconds behind it, while the centimetric gravity-capillary waves it raised outlive it and spread: the patch leaves a faint, longer trail. A film (a pond's organic matter, a fountain's surfactants) shortens all of it and lowers the slope (Cox and Munk's slick fit, R271's reading).

### The lee

What a lee is in the wind's terms is [wind-among-obstacles](wind-among-obstacles.md)'s (a solid obstacle's near lee at most 0.70 of the open wind to ten heights and 0.25 at five, its cavity gustier than the open wind, as `wind_street_tests.cpp` holds the trees to). **For the water** the onset decides it: a pool is glassy where its local mean and most of its gusts are under 0.6 to 1.5 m/s, so a lee at a quarter of a 4 m/s wind is glass with an occasional paw, and at 0.7 of it a rough surface like the open's, a little finer. Over a body larger than its lee the calm is a strip, not the body: a 40 m pool half behind a podium has a glassy half and a rough half, with a line between that the gusts move.

## The numbers chosen, and their ranges

| Number | Chosen | Range | Source |
|---|---|---|---|
| Onset of ripples at 10 m, the ramp's foot | 0.6 m/s | 0.6 (inception) to 1 m/s (first visible, observed) | Kahma and Donelan 1988, derived; the search result's 1 m/s |
| The ramp's top (ripples whole) | 1.5 m/s | 1 to 1.5 m/s | Beaufort 1's top; the swash's onset, W153 |
| Capillary-gravity relation | σ/ρ = 7.29 × 10⁻⁵ m³/s² (W338; 7.2 until then) | 7.22 (25 °C) to 7.42 (10 °C) × 10⁻⁵, less with a film | the relation (R271's reading); σ = 72.74 mN/m at 20 °C by IAPWS R1-76(2014)'s equation, over 998.2 kg/m³ |
| Gust field's intensity | the scene's 1 / ln(10 / z₀), held to [0.1, 0.5] | 0.09 (sea) to 0.43 (town) | Wieringa (wind.md) |
| Gust patch along the wind | 8 m | 3 to 20 m (Kaimal's L at 2 m is 11 m) | Kaimal, derived; the anecdotal few metres |
| Gust patch across the wind | half its length | not grounded: the V-shaped streaks say elongated, not by how much | Caulliez et al. 1998 (as quoted) |
| Ripple memory behind a gust | 1 s | 0.3 to 4 s (5 mm to 1.7 cm, clean) | 2 ν k² |
| The wind a ripple is felt at | the field's slice at 1 m over the level, as today | 1 to 2 m | W215 (`wind_places.cpp`) |
| Unresolved slope variance under a gust | Cox and Munk's clean σ² at the local wind less what the drawn bands show | the slick fit as the lower end | Cox and Munk 1954 (R271's reading) |

The two that are the engine's choice and not a source's number are said so in the table: the patch's width, and the intensity's clamp.

## The model within the frame budget (W338)

This is the shared ripple function [live-water-surface-grounding](live-water-surface-grounding.md#2-the-ripples-a-wind-raises-on-small-water) left to this row: a live body hands it the same wind, its own upwind reach and its surface's velocity, and takes stages 1 and 2 as a baked basin does. Three stages, each a function of the place and the world clock only (a replay is the same water), each costing a scene with no water nothing (the water branch is in the water modules alone) and each checked against a double reference in `domain/gfx/tests/water_reference.h` as every water term is.

1. **The table's onset and its capillary bands** (the CPU's, at load and at each redraw; one shader change). The table's amplitudes go to zero at and under 0.6 m/s and are whole from 1.5 m/s, smoothly, wherever the table is drawn (the load, the varying wind's redraw, the live wind's step), so light air on a pool is glass. Each band's wavenumber is the capillary-gravity relation's root at its frequency (the frequencies, and so the clock's wrap, are untouched), and its envelope travels at that relation's group speed, a whole number of cells a clock period as now. *Cost*: nothing per pixel beyond the envelope's speed (a multiply-add a band, or none if the ratio rides in a word of `gfx::WaterWave` that is free). *Checked by*: the table zero under the onset; the band at 1.7 cm moving at 0.23 m/s against the reference; the clock still wrapping with no jump; a sea's table (bands over 20 cm) the bytes it was within the relation's 0.5 %, or exactly where the capillary term is skipped above a wavelength. *Written* (2026-12-16, not yet compiled or run; [water](../subsystems/water.md#what-feeds-the-train)'s paragraph before that heading, "Ripples under a light wind"): behind `renderer.water.ripples`, off by default; no word of `gfx::WaterWave` was free, so the shader computes the ratio from each band's own k under a flag (`k_material_water_capillary`, bit 11 of the water class, and `k_water_surface_capillary`), and `WaterWave` stays 32 bytes and `WaterSurface` 648; σ/ρ is 7.29 × 10⁻⁵ by IAPWS's equation at 20 °C (below); a sea's amplitudes keep their bytes exactly and its wavenumbers move by the relation alone, no term skipped; the swell is not gated by the onset.
2. **Cat's paws.** The body's wind at a pixel is its wind times 1 + I g, g a frozen field of value noise (8 m along the wind, 4 m across, rms 1) carried down the wind at the body's speed, sampled at the pixel and 1 s upwind of it in time, the larger taken with the earlier's e⁻¹ (the ripples' memory). That wind sets, per pixel, the ripples' share (the onset's ramp at the local wind) on the bands shorter than 5 cm and the micro-roughness the footprint folds in (Cox and Munk's increment at the local wind). Under a light mean the basin is glass crossed by dark, drifting patches; under a fresh wind a rough surface whose roughness breathes with the gusts. *Cost*: two noise lookups (four hashed corners and a smoothstep each) and an exponential per water pixel, the order of W157's two noise lookups in the surf; estimated +0.02 to +0.05 ms at 3840 × 2160 where water fills half the frame (the sixteen bands cost +0.097 ms at 4K over four tenths of a frame, about 2.4 ps a pixel a band), **to be measured**, with the water modules' registers read before and after, since R372 found water the resolve's largest term. *Checked by*: under a mean of 0.3 m/s with no gust field the frame is the mirror's bytes; with the field, the patches' cross-correlation peak moves by the mean speed times the time between two frames; the share under the onset is zero pixel for pixel against the reference. *Written* (2026-12-22): [as written](#stage-2-as-written).
3. **A lee across a body.** In a scene with a field, the response is sampled on an 8 × 8 grid over each body (its mesh's square, 1 m above its level) when the free wind turns or the tile arrives, packed as 64 speed factors of a byte into two material entries, and read bilinearly per pixel as the local factor on the body's wind, so a podium's shelter is a glassy strip with the gusts' paws crossing its line. The body's sea (heights, the shore) keeps the area's one wind. *Cost*: one bilinear read of two entries a pixel; the CPU's 64 samples a body a turn. *Depends on W230*: until the cavity's floor is held to its source, a pool behind a block draws its reversed wind faithfully, and that is the model's answer, not the water's.

**What it does not do.** Fountain jets and the rings their fall makes on a basin (a falling stream's impact is not the wind's: a fountain is a source of its own, unrowed); a pond's film by place (a scene field for a slick would be a schema change, not proposed here); the wrinkles under the onset (10⁻⁴ of slope, nothing a pixel shows); the lee's effect on the shore's train.

## Stage 2 as written

2026-12-22; not compiled or run. Behind `renderer.water.gusts`, off by default, and only beside `renderer.water.ripples` ([water](../subsystems/water.md), "Cat's paws"). Where the code settles what the plan above left open:

- **The field's variance is 1 at every point.** Plain value noise varies most at its lattice's corners and a quarter as much at a cell's middle, which would put a paw at every corner and none between; the interpolated value is divided by its own standard deviation there. It is never more than 2√3 ≈ 3.46 deviations.
- **The memory is a second of the pattern's own travel**: the field that far further upwind is what was over the place then. The amplitude keeps e⁻¹ and the variance e⁻², and the larger of now and then is taken for each.
- **The slope is Cox and Munk's at the gust, scaled by the onset's share squared, less what all sixteen bands hold there**, resolved by the footprint or not, and never under 0. A young sea's bands already hold more than Cox and Munk's fit (derived: a tail at three times its level, 0.03 at a pond's fetch, against 0.008 at 1 m/s), so on a small pool the paws are the bands' alone and the term is for a longer reach.
- **Far water keeps the paws' mean.** The field fades from a footprint of 2 m to nothing at 4 m, and what it loses is put back as two winds a deviation either side, so the onset's curve is not read at the mean alone.
- **The pattern's speed is a whole number of cells a clock period**, within 0.0039 m/s of the wind, so it wraps with the clock.

**What it does not do**: the pattern keeps the speed and the direction of the scene's load when a live or hand wind changes them, while its strength follows; a body with no table (a calm load) has no paws whatever the wind does later; a varying, hand or live wind that has never passed the onset has no grid to draw bands on, so its paws are the lobe's alone; the change of the share across a paw's edge is left out of the normal (metres against a ripple's centimetres); and a lake whose shortest band is over 5 cm (derived: a reach past about 1 km at 1 m/s) shows its paws in the lobe alone. At a mean of 0.3 m/s the strongest gust the field holds is 0.82 m/s, where the onset's share is under a fifth, so paws there are rare and faint; they show from about 0.5 m/s.

**The cost**: not measured. The estimate above stands: two lookups of the field a pixel, and one multiply and add a band.

## Sources, and how far each was read

- Perrard, S., Lozano-Durán, A., Rabaud, M., Benzaquen, M. and Moisy, F. (2019). Turbulent windprint on a liquid surface. *J. Fluid Mech.* 873. Read: arXiv 1809.07387's abstract and the first two thirds of its HTML rendering (ar5iv), arXiv's non-exclusive distribution licence; numbers only.
- Paquier, A., Moisy, F. and Rabaud, M. (2015). Surface deformations and wave generation by wind blowing over a viscous liquid. *Phys. Fluids* 27. Read: arXiv 1509.05467's abstract, the same licence.
- Kahma, K. K. and Donelan, M. A. (1988). A laboratory study of the minimum wind speed for wind wave generation. *J. Fluid Mech.* 192, 339–364. Read: the abstract on cambridge.org (© Cambridge University Press).
- Heiler, I. and Kahma, K. (2015). Moving fetch and cat's paws on calm sea surface. EGU General Assembly, EGU2015-13180. **Not read**: its PDF did not yield text; a search result's summary only, used for no number.
- Dorman, C. E. (1971). The relationship between microscales and wind-wave spectral development. Doctoral thesis, MIT and WHOI. **Not read** (the repository refused the fetch); a search result's summary of its abstract only, used for no number.
- Caulliez, G., Ricci, N. and Dupont, R. (1998). The generation of the first visible wind waves. *Phys. Fluids* 10, 757–759. **Not read**: a search result's quotation of the abstract.
- Deike, L., Berhanu, M. and Falcon, E. (2012). Decay of capillary wave turbulence. arXiv 1207.3228. **Not read**: a search result's summary, for Lamb's 2 ν k² and a film's stronger damping.
- Cox and Munk (1954), the capillary-gravity relation, Donelan and Plant (2009), Caulliez's tank, Lamont-Smith and Waseda (2008): as [live-water-surface-grounding](live-water-surface-grounding.md#sources) read them. Kaimal, Wieringa, IEC 61400-1, Taylor: as [wind](wind.md) read them.
- LibreTexts, *Oceanography 101*, "Cat's Paws" (CC BY-NC-SA): a search result's summary; **no number taken** (the licence excludes nothing from reading, and nothing here is copied).
- IAPWS R1-76(2014), *Revised Release on the Surface Tension of Ordinary Water Substance* (W338). **Not read whole**: its PDF did not yield text; the equation, 235.8 τ^1.256 (1 − 0.625 τ) mN/m with τ = 1 − T / 647.096 K, from search results quoting it and a statistics package's documentation naming it; the values at 10, 20 and 25 °C computed from it here (74.2, 72.74, 71.97 mN/m), and water's density at 20 °C, 998.2 kg/m³, from textbook tables a search returned.
- Wikipedia, "Capillary wave" (CC BY-SA 4.0; W338): read, for the relation and its slowest wave (1.7 cm, 0.23 m/s); no number copied that the relation does not give.
- Banner et al. (1999), *J. Phys. Oceanogr.* (W338; the search named it by author and year only). **Not read**: a search result's quotation, for the smooth-flow roughness 0.11 ν / u* under about 3 m/s.

## Not settled by reading

- The onset's value by temperature: Kahma and Donelan's full text was not read here or by R271.
- A cat's paw's measured size, life and spacing: no measurement was read; the 8 m patch is Kaimal's scale at 2 m, not an observation of paws.
- The smooth-flow roughness 0.11 ν / u* behind the 0.6 m/s: no longer from memory, but read only as a search result quoting Banner et al. (1999, *J. Phys. Oceanogr.*: "most authors" use it for smooth flow under about 3 m/s, after Smith 1980 and Large and Pond 1981) and a meteorological institute's report deriving it; neither opened whole. A coefficient of 0.18 to 0.2 has been used too (a search result's quotation), which would lower the onset by about 5 % (u* / κ ln(10 m / z0) at u* 2 cm/s and ν 1.5 × 10⁻⁵ m²/s: 0.585 m/s at 0.11, 0.555 at 0.2).
- Whether a tank's short-fetch slope spectrum sits under Cox and Munk's clean fit by a factor: the bound is used as a bound.
