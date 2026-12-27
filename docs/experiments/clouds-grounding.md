# Clouds, grounded: their layers, their darkness, their shapes and their behaviour (R334, 2026-12-07)

**Read and designed, nothing built and nothing run.** The owner asked on 2026-12-07 for "more realistic clouds", with different layers, different darkness and heaviness, and better shapes and behaviour. The project's rule is that anything standing for the real world starts from its research ([AGENTS.md](../../AGENTS.md#rules-that-are-reviewed)), so this page does that first and then proposes four stages for the owner to choose from, each a roadmap row ([R337 to R340](../roadmap.md#r--the-renderer-core-and-ray-traced-lighting)). No number here was measured tonight. The engine's own figures are quoted from the pages that measured them, and the scaled costs say how they were scaled.

**How the sources are marked.** Each source is marked by how far it was read: **read** (the page or the paper's text was read through the fetch tool), **search summary** (the search tool's reading of a page, used only where it is named as such), or **not read**. No PDF was parsed on 2026-12-07 (one was read as text on 2026-12-23, Banghoff et al.). One fetch saved a PDF to disk; it was not opened and none of its figures is used ([below](#not-read-and-not-grounded-here)). A licence or terms line is given for every source. Numbers taken from a paper's text are cited to the paper. No code or data from any source is used.

## What the engine draws today

The far-field cloud layer is one slab of procedural cloud in the volumetrics capability ([volumetrics](../subsystems/volumetrics.md#the-far-field-clouds), roadmap R83, R112, P7):

- **One layer** between `base_m` and `top_m` (1,800 to 4,200 m by default). It is shaped by `coverage`, `type` (0 is a thin flat layer, 1 a tall heaped one) and `seed` (`engine.scene.MediumClouds`).
- **The shape** is value-noise fbm of three octaves from 4,096 m cells, remapped by inverted Worley cells of 2,048 m (the Perlin–Worley of the production renderers). It is multiplied by a height profile, thresholded by the coverage and eroded by 512 m Worley cells. The extinction in a core is one constant, 0.04 /m.
- **The march** runs at a quarter of the view's resolution on each side, 48 samples a texel, with a two-lobe Henyey–Greenstein phase, four samples towards the sun, one isotropic octave of multiple scattering (0.3 at a quarter of the optical depth), the sky's ambient light, and the air in front from the sky's aerial table. The upsample is a cubic B-spline. The result is composited into **sky pixels only**.
- **The drift** is the closed-form integral of the terrain's wind record aloft (its strength times 8 m/s times 2), on the world clock. Without a wind record the clouds drift on a steady 16 m/s.
- **Its shadow** reaches only the froxels (a 128 × 128 map of 23 m texels, about 3 km across: the froxels' 1.5 km reach either side of the eye). The ground is not shadowed, and a cloud in front of a surface is not drawn, so with the eye in or above the layer every cloud seen against the ground is missing.

What the owner sees is therefore one kind of cloud at one height, with one darkness, which never forms, grows or rains, and which casts no shadow on the ground. The forest names no clouds at all (its medium block is `{"dust": {"scale": 0}}`, [campfire-flame](campfire-flame.md#the-clouds-the-cause-and-the-fix)).

## The layers: genera, heights and cover

**Ten genera on three levels** (WMO International Cloud Atlas, 2017 edition, "Levels", table 6; read):

| Level | Genera | Polar | Temperate | Tropical |
|---|---|---|---|---|
| High | cirrus (Ci), cirrocumulus (Cc), cirrostratus (Cs) | 3–8 km | 5–13 km | 6–18 km |
| Middle | altocumulus (Ac), altostratus (As), nimbostratus (Ns) | 2–4 km | 2–7 km | 2–8 km |
| Low | stratus (St), stratocumulus (Sc), cumulus (Cu), cumulonimbus (Cb) | 0–2 km | 0–2 km | 0–2 km |

The atlas says the levels overlap and their limits shift with latitude. Altostratus often reaches higher than the middle level. Nimbostratus usually extends into the other two levels. Cumulus and cumulonimbus have their bases in the low level and their tops often in the middle and high levels.

**The engine's default slab of 1.8 to 4.2 km therefore straddles the top of the low level and the middle level.** It is neither a fair-weather cumulus field nor an altocumulus sheet. A layer should name its genus, and its heights should follow from the genus and the latitude, which the sky provider already knows.

**Thickness and size.**
- A cumuliform cloud is about as wide as it is deep. Fair-weather cumulus are about 1 km and a thunderstorm about 10 km (Stull, *Practical Meteorology*, §6.6; read).
- Cloud sizes are **lognormal**, with a long tail towards large clouds. Stull's worked example has a dominant width of about 800 m. A measurement over the globe says otherwise at large sizes: from nine satellites' images, cloud areas follow a **power law** from about 3 km² to 3 × 10⁵ km² (DeWitt et al. 2024; abstract read). The two differ in form, and the measured range starts above a fair-weather cumulus's size.
- A thunderstorm's stem is 10 to 15 km wide and about as deep. Its anvil spreads near the tropopause, whose equilibrium level is often 8 to 15 km above the ground. A long-lived storm in strong upper winds spreads its anvil about 100 km across and 300 km downwind (Stull §14.1; read).
- The cumulonimbus of the mature stage is 12 to 18 km deep (NWS Spotter's Field Guide; read).
- Cumulus bases in temperate areas are usually below 550 m above the ground and reach 2.4 km. In arid and mountainous areas they can be over 6 km. These are an encyclopaedia's figures (Wikipedia, "Cumulus cloud") and pin nothing: the US weather service's page it cites is reachable only as an archive's copy and was **not opened**, and the service's present page on the ten basic clouds (noaa.gov, read 2026-12-23) gives no base heights.
- In a marine stratocumulus deck at Ascension Island in August, the boundary layer was 1.3 to 1.7 km deep through one day, under an inversion averaging about 1.6 km (Zhang and Zuidema 2019; read).

**Cover.** About 67 % of Earth's surface is typically under cloud. Fewer than 10 % of skies over the ocean are completely clear at any time, against about 30 % over land (NASA Earth Observatory, "Cloudy Earth", MODIS 2002–2015; read). So a scene's default should be partly cloudy, not clear.

## What makes a cloud dark or heavy

**Darkness is optical depth, and optical depth is water.** Cloud droplets scatter visible light almost without absorbing it: the single-scattering albedo is about 0.999996 at 645 nm, and the asymmetry parameter g is 0.85 to 0.86 (Davis, Forster, Diner and Mayer, arXiv 2011.14537; read to 100,000 of 182,000 characters). A cloud is grey from below because it reflects most of the light back up, not because it absorbs it.

**Extinction from water.** The extinction coefficient of droplets is σ = 3 LWC / (2 ρ_w r_e), where LWC is the liquid water content and r_e the effective radius. This page uses that standard relation; it was not read in a source tonight, so it is checked against a number that was. Davis et al. give 15.82 /km for 0.1 g/m³ at 645 nm, rising to 16.70 at 2,130 nm, for a size distribution of r_e = 10 µm (effective variance 0.1; their table 1 and figure 4). The relation gives 15 /km at the same 10 µm. The 5 % between them is not a spread of radii, since both take 10 µm: the relation takes the large-drop limit of the extinction efficiency, 2, and the paper's Mie calculation a little more.

**The engine's one constant, 0.04 /m, is about 0.27 g/m³ at 10 µm.** That is a plausible cumulus core. Cumulus hold up to 1.25 g of water per kg of air at mid-cloud, about 1.1 to 1.4 g/m³ in air of 0.9 to 1.1 kg/m³ (3 to 1 km up; this page's arithmetic), and none at the base or the top. Their droplets run from about 5 µm to 20–30 µm **in diameter** in the upper cloud (radii of 2.5 to 15 µm), at 23 to 1,300 per cm³ in temperate clouds. These are still an encyclopaedia's figures (Wikipedia, "Cumulus cloud"): the papers it cites, Stommel 1947 and Warner 1969, are at a publisher that refused the fetch and were **not opened**, so they pin nothing. **One cumulus measured from an aircraft held more**: over the Loess Plateau on 2020-07-30, a thick, drizzling one about 3 km from base to top, 0.43 ± 0.51 g/m³ on average and 2.83 at most, 10 to 2,680 droplets per cm³ (768 on average; the 10 is the paper's own threshold for cloud), effective radii of 2.2 to 7.7 µm (5.2 on average) and droplets to 38 µm across at the top (Cai et al. 2022; read). At those means the relation above gives about 0.13 /m, three times the engine's constant, and 0.10 at the 6.7 µm of the cloud's top (this page's arithmetic: a ratio of means and not a mean of ratios; one continental cloud, with an effective radius half the 10 µm the comparison takes). It is the same quantity, but a mean over the whole cloud, where the engine's constant is the most its field reaches, in a core.

**A stratocumulus deck**, a year of it on the Atacama coast (Schween, del Rio, García, Osses, Westbrook and Löhnert 2022, ACP, CC BY 4.0; read to 100,000 of 159,000 characters):
- Its liquid water path averages about 20 g/m² in summer and 70 g/m² in winter.
- It is about 300 m thick at night in spring and fall and 400 m in winter.
- Its base is at 500 to 1,100 m.

Stratocumulus retrievals use τ = 9 LWP / (5 ρ_w r_e), a fifth more than the uniform cloud's 3/2 for the same water (Cadeddu, Ghate and Mech 2020, AMT, CC BY 4.0, after Painemal and Zuidema 2011; read). At 10 µm that gives τ ≈ 3.6 to 12.6 for the deck's seasonal means (this page's arithmetic). Drizzle begins in the cloud above about 150 g/m², and closed cells rain above about 200 g/m² (Cadeddu et al.): τ ≈ 27 and 36.

**So a non-raining deck is τ of a few to about a dozen, and a deck that rains is past twenty-five.** Water content for St, As and Ns, and ice content for cirrus, were **not read**; they are owed to R337.

**How dark the base is.** The δ-Eddington two-stream transmittance of a cloud of optical depth τ, lit at a cosine μ₀ of the sun's zenith angle, is

    T = [(2 + 3μ₀) + (2 − 3μ₀) e^(−τ/μ₀)] / [4 + 3(1 − g) τ]

(Davis et al.; read). With no absorption, what is not transmitted is reflected: the top's albedo is 1 − T. At g = 0.85 the base's light, as a share of the light above the cloud, is (this page's arithmetic):

| τ | 5 | 10 | 20 | 50 | 100 | 200 |
|---|---:|---:|---:|---:|---:|---:|
| sun overhead (μ₀ = 1) | 0.80 | 0.59 | 0.38 | 0.19 | 0.10 | 0.05 |
| sun at 60° (μ₀ = 0.5) | 0.56 | 0.41 | 0.27 | 0.13 | 0.07 | 0.04 |

The τ = 5 column agrees with Davis et al.'s range, which they state at g = 0.85 as about 0.32 at a grazing sun to about 0.82 overhead: the formula gives 0.32 grazing and 0.80 overhead at g = 0.85 (0.82 at g = 0.86, their droplets' g at 645 nm). Bohren and colleagues found that an optical depth of about 10 hides the sun's disc completely (cited by Davis et al.; Bohren's paper not read). Davis et al.'s convective example has τ = 40 at its centre and 22 on average.

**This table is the "heaviness" the owner asked for.** A thin layer of τ ≈ 5 lets through most of the light. A storm's τ of a hundred or more lets through a tenth or less, and its base is an order of magnitude darker than a thin stratocumulus's. Optical depth is extinction times thickness, so a cloud gets heavier with water and with depth.

**Where the light builds up, and where it does not.**
- **The silver lining**: with g = 0.85, droplets throw most of their light forward. A cloud's thin edge seen towards the sun is the brightest thing in the sky. Today's two-lobe phase function (0.7 of g 0.8, 0.3 of g −0.3) is in that range.
- **The dark edges and the inner glow**: in the diffusion regime, well above τ ≈ 5 (Davis et al.), light scattered many times fills the cloud's interior. A sunlit surface seen from the sun's side is brighter just inside it than at it. Guerrilla's 2023 voxel clouds name both "darkened edges" and "inner glow" as effects they approximate ("Nubis Cubed" page; read, no numbers). Their 2015 "powder" term was not read.
- **Multiple scattering's share**: because the single-scattering albedo is 1 to six figures, no light is lost inside the cloud. Every share that single scattering drops has to come back as multiple scattering. One octave at 0.3, as today, cannot reach the table's base brightnesses for thick clouds.
- **The production answer** is a sum of octaves, each with less optical depth, a weaker contribution and a flatter phase function. This is Wrenninge and colleagues' approximation. Unreal's volumetric cloud material exposes it as 0 to 2 octaves with contribution, occlusion and eccentricity of 0.5 each by default (Unreal Engine documentation, "Volumetric Cloud component properties"; read). Wrenninge's own course notes were not read. **R337 holds the octaves to a reference, not to the eye**: [below](#stage-1-r337-layers-with-their-genera-lit-by-their-water).

## Shapes by process

**Convection: towers, anvils, streets and cells.**
- **Towers**: a cumuliform cloud is about as wide as it is deep, with a flat base near the top of the boundary layer and a rounded, cauliflower top. A congestus is crisp and fills much of the troposphere. A cumulonimbus calvus begins to fuzz at its top, and a capillatus has a fibrous ice anvil (Stull §6.4 and §14.1; read). Above the strongest updraft an overshooting dome rises above the anvil, and mammatus lobes hang beneath it.
- **Streets**: in light to moderate wind, fair-weather cumulus line up in streets along the mean wind, spaced about twice the boundary layer's depth (of the order of 1 km). They are organised by horizontal roll vortices (Stull §6.3; read). Ten warm seasons of radar over Oklahoma put the spacing a little wider: about 2.8 times the depth from noon to four and mostly 1 to 7 over the day, 2 to 10 km apart, often within 10° of the boundary layer's mean wind (Banghoff et al. 2020; read).
- **Cells**: over a warmer sea, streets turn into mesoscale cellular convection, open or closed cells 5 to 50 times the boundary layer's depth, about 10 to 100 km across.

**Stratiform sheets and fronts.** Ahead of a warm front the cloud thickens and lowers from cirrostratus through altostratus to nimbostratus over a day or a little more, under a frontal surface that rises about 1 km for every 300 km (Penn State, METEO 3, "Warm fronts and stationary fronts"; read). Nimbostratus bases can come down to a few hundred feet. The lift there is a few centimetres a second. Along a fast cold front it is metres to tens of metres a second, in lines of storms.

**Wave clouds.**
- Air crossing a ridge oscillates at the Brunt–Väisälä frequency N, so lee waves stand at a wavelength λ = 2π M / N (Sachsperger, Serafin and Grubišić 2015, §2.3 and figure 5, where it is the limit for waves on an inversion under a uniform stable layer, their observed ones 4.4 km; read. First taken from Stull §17.7). Stull's example has a wind M of 30 m/s and N of 0.0129 /s, which gives 14.6 km.
- Lenticular clouds form at the wave crests where the lift passes the condensation level, about 125 m per °C of dew-point depression. A cap cloud sits on the ridge and rotor clouds form beneath the crests.
- **They stand still relative to the ground while the air flows through them.** They are the one kind of cloud that does not drift.
- Lee waves are 5 to 35 km long, about 10 km on average (EUMeTrain, "Physical Background of Lee Waves"; read). A search summary's 3 to 40 km elsewhere was not read.

**Edges: a measured fractal dimension, and what it asks of the noise.** Cloud perimeters have a fractal dimension of 1.35 ± 0.05 over about 1 to 1,000 km (Lovejoy 1982, *Science* 216, 185–187, doi 10.1126/science.216.4542.185, whose publisher refused the fetch; the figure and its range as Rees et al. 2024 restate them, §1, read, who also list later studies from 1.18 for cumulonimbus, 1.19 and 1.28 for cumulus fields and 1.37 for cirrus up to 1.56 and 1.77 for the largest clouds: it varies from cloud to cloud), so a cloud's surface has about 2.35 (one more; Stull §6.7, read). A fractional Brownian surface of Hurst exponent H has dimension 3 − H, which gives H ≈ 0.65. With the octaves a factor 2 apart, **each octave's amplitude should be about 2^(−0.65) ≈ 0.64 of the one before** (this page's arithmetic). Today's weights, 0.625, 0.25 and 0.125, fall by 0.4 and then 0.5. That gives a smoother edge than the measured one, over only three octaves. R337 sets the gain from the dimension and checks it: it box-counts the perimeter of the field's shadow on a grid, as Stull describes, and holds it near 1.35.

**What the published real-time renderers do.**
- **2.5D procedural (Guerrilla 2015 and 2017, Frostbite 2016, Unreal)**: a two-dimensional weather map of coverage, type and precipitation decides where cloud is. Tiling 3D noises (Perlin–Worley for the body, Worley for the detail) carve it, under a height profile per type. Guerrilla's system drew Horizon Zero Dawn's skies "in under two milliseconds" on a PlayStation 4 (Guerrilla's "Nubis Evolved" page; read). The 2015 slides were not read (they are the saved PDF below). The engine's layer is this family, without the weather map or the types.
- **Voxel clouds (Guerrilla 2022 and 2023)**: cloudscapes shaped by fluid simulation are stored as voxels, compressed, and marched with the help of compressed signed distance fields. Dense voxel data is upscaled at render time, and light sampling is accelerated ("Nubis Cubed" page and the PlayStation blog on Burning Shores; read, no numbers). The team's rule was that each improvement had to cost no more than the system it replaced. Their earlier attempt, a voxel field solved per cloud in Houdini at about 10 s a cloud on the CPU, was too slow for the game (80.lv interview; read).
- **Measured march costs** (Toft, Bowles and Zimmermann, Studio Gobo, arXiv 1609.05344; read), at 1920 × 1080 on a GTX 1080: 128 steps at full resolution took 297.7 ms, 8 steps at half resolution 2.3 ms, and 8 steps at a quarter with jitter and temporal antialiasing 2.4 ms. Their steps are not ours, so only the scaling with resolution and steps is taken.
- **Neural approaches** (several on arXiv in 2025–2026; search results only) are not proposed. A network trained for the engine's clouds is outside [plan 12](../plan/12-ai-usage-policy.md)'s rule for runtime models.

## Behaviour

**Drift by the wind at each layer's height.**
- Clouds do not all move with the wind at their tops. Tropical cumulus move with the wind near their base, and the winds at base and top differ by 1 to 2 m/s. Cirrus, the tracers at jet level, may not move with the jet-level wind (the source suggests they lag it, a slow bias of up to 5 to 6 m/s before correction, and says it has not been conclusively shown). Winds measured by tracking clouds miss radiosondes by 3–4 m/s rms below 700 hPa, 4–6 m/s between 700 and 400 hPa, and 6–8 m/s above (NCEP, "Cloud motion winds"; read).
- Thunderstorms move with the mean wind of the lowest 6 km (Stull §14.1; read).
- Aloft, the polar jet's core sits near 9 km at 25 to 100 m/s, about 40 m/s as a three-month mean. The subtropical jet runs at 40 to 80 m/s in the winter hemisphere (Stull §11.8; search summary). NOAA's page has the jets typically near 9.1 km, between about 6 and 13 km, strongest in each hemisphere's winter and past 120 m/s at their fastest (JetStream, "The Jet Stream"; read); the means by jet have no primary read.
- **So a low layer drifts at its base's wind, a storm at the 0–6 km mean, and a high layer several times faster** than the 10 m wind the scene names. Today's single "strength × 16 m/s" has the right order for the middle levels only. How the wind grows with height above the boundary layer (the geostrophic and thermal wind) was not read tonight, and R337 owes it. The near-ground profile is already grounded in [wind](wind.md#the-wind-near-the-ground).

**Lifetimes.**
- A thunderstorm cell lives 30 to 60 minutes through its cumulus, mature and dissipating stages (NWS; Stull §14.1; read). A pulse storm's shower lasts about 15 minutes, a supercell hours, and a mesoscale convective complex 6 to 12 hours (Stull). The US storms laboratory has a supercell past one hour and a mesoscale convective system, the class the complex belongs to, past 12 (NSSL, "Severe Weather 101: Thunderstorm Types"; read).
- **A fair-weather cumulus lives minutes, and a small one fewer.** In a 25 m large-eddy simulation of trade cumulus (BOMEX), three representative clouds of 240, 597 and 1,161 m equivalent diameter were followed for 12, 18 and 24 minutes (the paper's conclusions say 12 to 18), with bases near 550 m and the largest class's updrafts peaking at 2.8 m/s (Maury et al. 2022, AMT, CC BY 4.0; read). Small clouds live notably shorter. About 2,150 clouds were tracked in a 12.8 km domain over 30 minutes, and 970 completed a life cycle. The per-class lifetimes are in a table that was not in the extracted text, so they are not read.
- Clouds dissipate by precipitation or entrainment, whatever their lifetime (Witte, Chuang and Feingold 2014, ACP; abstract read). Their base area goes with their upper area and their height (Dawe and Austin 2012, ACP; abstract read). A search summary of the latter's text, not read here, says nearly a third of 3,171 tracked clouds lived under 4 minutes. The lifetime distribution is owed to R340 before a number is pinned.

**The day.**
- Over a marine stratocumulus deck, cloud is thickest at night and near sunrise and thinnest in mid-afternoon. At Ascension Island in August the daytime cover falls from about 54 % mid-morning to 42 % mid-afternoon, and the liquid water path peaks at night on clean days (Zhang and Zuidema 2019, ACP, CC BY 4.0; read).
- On the Atacama coast the deck is present about 90 % of winter and spring nights, about 30 points less often by day, and nearly never on summer afternoons. Its water peaks at night and is least in the early afternoon, with a day's amplitude of about 70 g/m² in winter, against the winter mean of 70, and 17 in summer, against 20. **It evaporates from its base around noon and forms again in the afternoon or evening**, its base rising 50 to 100 m from sunrise (Schween et al. 2022; read).
- Over land the near-ground wind peaks in the afternoon, when convection mixes the air aloft down ([wind](wind.md#the-wind-near-the-ground), Stull 1988). Fair-weather cumulus follow the same heating. Their timing and amplitude were not read tonight and are owed to R340.

**Fronts.** A warm front's cloud arrives high and thin and lowers into rain over a day or more (above). A cold front's arrives as a line of storms. The scene's wind climate already has a synoptic time scale: knots of its weather process are `synoptic_h` apart, 48 h by default, for fronts and highs passing every three to five days ([wind](wind.md), `engine.scene.WindClimate`). **A front can be that process's shift, so the clouds and the wind tell the same story.**

**Precipitation shafts and virga.**
- Rain falls from a storm's base downwind of its main updraft. Further downwind the rain evaporates before reaching the ground, as virga (Stull §14.1; read).
- A large drop, 1.5 mm in radius, falls at about 9.3 m/s at 70 kPa, the largest at about 11 m/s, and drops over about 2.5 mm in radius break up (Stull §7.6; read). Larger drops are seen, though rarely: the largest reported are 4 to 5 mm in radius, and of some 2.4 × 10⁸ observed drops 0.4 % were 2.5 mm or more, which puts the practical limit at 2.5 to 4 mm (Loftus and Wordsworth 2021, §3.4 and §4.3; read).
- A shaft therefore leans by the change of wind between the cloud base and the ground over the drops' fall speed: 5 m/s of shear over 9.3 m/s of fall gives about 28°, for the large drops. A shaft's smaller drops fall more slowly and lean further, and snow further still. The fall speeds of the smaller drops and of snow were not read.

## The design, staged

### What holds across every stage

- **One field, the plan's three tiers** ([04 §4.2](../plan/04-renderer.md#42-frame-architecture), the 2026-09-24 note): the clouds are the participating medium's far field. The density a pixel's march reads is the density a froxel reads when a cloud comes down into the froxels' reach (stage 3), so a cloud crossing from far to near does not pop.
- **The model and the drawing are separate, as the sky's are** ([ADR-0048](../adr/0048-the-sky-is-a-providers-model-drawn-by-the-renderer.md)).
  - The *model* is the layers, their genera, the weather map and its behaviour. It is content and stays a capability that can be removed ([ADR-0027](../adr/0027-additive-capabilities.md)).
  - The *drawing* is the density function, the march and the lighting. It goes in `domain/gfx` as a shader file with no bindings, as `sky.slang` is, with a double-precision mirror for its tests. This lets the reference path tracer, which is a `domain/gfx` shader and cannot include a capability's file, march the same clouds.
  - This is a decision for the owner and would be an ADR ([below](#what-the-owner-is-asked-to-decide)). Today the clouds are part of `volumetrics`, which requires the terrain.
- **A scene that names no clouds draws exactly what it draws today.**
  - The march is a frame pass that is not registered.
  - The resolve's read of the cloud shadow (stage 2) is behind a specialization bit, so that scene's pipeline compiles none of it.
  - A scene that names today's block draws today's single layer until its block is rewritten. Nothing is kept for compatibility: the committed scenes and the proofs of concept are migrated with the change.
- **No shader holds a world position** ([ADR-0053](../adr/0053-world-positions-are-f64-and-the-gpu-sees-none.md)): the weather map and the noise are reduced to their periods on the CPU in f64, as the drift is today.
- **No history.** The clouds are a closed function of the seed, the world clock and the sky's hour, as the wind's climate is. A capture at time t is the same picture however t was reached.
  - Where the drift's world clock and the weather's sky hour disagree, the page that builds it says which one each reader takes ([ADR-0056](../adr/0056-one-world-clock-and-the-days-length.md); [volumetrics](../subsystems/volumetrics.md#the-far-field-clouds) records the tension today).
  - Gameplay reads cover, precipitation and visibility from the CPU's function, never from the picture.
- **Temporal accumulation and upscalers are options, never the cost.**
  - Every stage's cost below is without them.
  - Updating a share of the march's texels each frame and reprojecting the rest is a tunable that is off. If it is built, it is measured against the full march and its error is stated.

### How the costs are scaled

Nothing was flown tonight, so every cost is scaled from the engine's own measurements. The march's share is taken from two flights of [volumetrics](../subsystems/volumetrics.md#what-it-costs) at 1920 × 1080, both in `msvc-debug` (the same SPIR-V as a release build) and neither on a quiet machine, so they are upper bounds:

- The erg's sky turn, with the cloud layer and with the dust and the plumes: the medium took 0.505 ms.
- The campfire with no fire, with dust but no clouds: 0.195 ms.

The froxel passes are a fixed grid and the apply is per pixel in both flights, so **the march and its upsample take at most about 0.31 ms at 1080p over the sky turn's views** (0.505 − 0.195, a difference of two scenes' flights). It is an upper bound for that view, because the erg's plumes add to the fill as well. **How much of the turn's views was sky was not recorded** on either page, so 0.31 ms is that turn's share of the sky, not a measured full sky; the scalings below assume the turn was mostly sky, and they would be low if it was not.

The march scales with its texels and its samples, and the upsample with the sky's pixels:

- **At 3840 × 2160, today's layer over a full sky is about 1.25 ms** (a scaling: four times the texels at a quarter of the view's resolution, 4 × 0.31).
- On a view that is partly sky it costs that share of 1.25 ms.
- **Measured alongside it:** the medium's froxels at 4K already take 0.96 ms of the forest's stand on its own ([frame-waits-on-the-card](frame-waits-on-the-card.md#the-forest-by-pass)), where the frame on the card is about 18.9 ms (the resolve's 10.4 ms is 54 to 55 % of it).

For the vertex path's card, the Maxwell Titan X, the scaling is by arithmetic throughput. By the vendors' published single-precision figures, which were not re-read for this page, it is about 6 TFLOPS against about 105 for the RTX 5090: a factor of about 17. A march that waits on its texture reads would scale by memory bandwidth instead, by the same vendors' figures (also not re-read) about 336 against 1,792 GB/s, a factor of about 5. The vertex path's figures below take the 17 and are therefore the pessimistic end; neither is a measurement.

**What each cost below is.** Only the 0.505, 0.195 and 0.96 ms above are measurements, and none of them was taken on a quiet machine. Today's layer at 4K (1.25 ms) is a scaling of their difference. Every stage's cost is an **estimate** built on that scaling or on none, and says so in the [table](#the-stages-side-by-side). What would measure each: the medium's own GPU timer (the flight summary's `medium.gpu_ms`, as [volumetrics](../subsystems/volumetrics.md#what-it-costs) reads it) on a branch's binary against main's, at 3840 × 2160 under `--raster rt --shadows rt` with no temporal accumulation, once looking up at a full sky and once on the forest's stand, as a pair; for stage 2 the resolve's register count from the driver as well; for the vertex path, the same pair on the vertex-path card.

### Stage 1 (R337): layers with their genera, lit by their water

**What it draws.** Up to four layers, each naming a genus family:

| Layer | Genera |
|---|---|
| Low cumuliform | Cu, and Cb when stage 4 grows it |
| Low stratiform | St, Sc |
| Middle | Ac, As, Ns |
| High | Ci, Cc, Cs |

Each layer's base and thickness default from the atlas's table for the sky provider's latitude, and the scene can override them.

- **Darkness from water**: each layer's extinction comes from a liquid or ice water content and a droplet radius by genus, not from one constant. A sheet and a storm are therefore as different as the [table](#what-makes-a-cloud-dark-or-heavy) says.
- **Shapes by genus**:
  - cumulus as towers about as wide as they are deep, with lognormal sizes, flat bases and rounded tops;
  - stratiform sheets thin and wide;
  - altocumulus in cells;
  - cirrus as a high shell of fibrous streaks along the wind's shear, with no march, its optical depth in closed form.
- **The weather map**: a two-dimensional procedural field of coverage, genus and precipitation over the world's grid. Each layer drifts at its own height's wind, taken from the scene's wind (`Sky.wind`), the terrain's record where the scene has one, or the stand-in.
- **The noise gain** set by the clouds' fractal dimension ([above](#shapes-by-process)).
- **Multiple scattering as octaves**, and the dark edge as its own term.
- **Adaptive steps**: no samples where the weather map is clear, longer steps with distance, and an early exit below 1 % transmittance. This is today's open item ([volumetrics](../subsystems/volumetrics.md#not-yet)).
- **Still in sky pixels only.**

**How it is held to the research.**
1. **The reference path tracer marches the same clouds by brute force.** That makes it the fourth reader of ADR-0048's shared drawing, alongside the resolve, the ray path and the CPU mirror.
2. The cheap march's octaves are fitted once against it, on a slab and on a tower, and then pinned.
3. A CPU case holds a uniform slab's base and top brightness at τ = 5 to 200 to the δ-Eddington table within a stated tolerance.
4. A CPU case box-counts the field's shadow perimeter near 1.35.
5. The water contents and the ice clouds are read before they are pinned (owed).

**Cost** (an estimate on a scaling, without temporal accumulation): the cumuliform layer as today, about 1.25 ms over a full 4K sky (scaled). The adaptive steps should take most of a clear share back, by an amount that has to be measured. A marched middle layer costs in proportion to its samples, and the high shell is a few texture reads a texel. **About 1.3 to 2.0 ms over a full sky at 4K (estimated), and its sky share of that on a scene with little sky**. A scene with no clouds costs nothing.

**On the vertex path**: the march is a compute pass and runs on any card. At 1920 × 1080 with a quarter of the texels and 48 samples it would be about 0.31 × 17 ≈ 5.3 ms by arithmetic throughput (about 1.6 ms by bandwidth), which is too much. The baseline tier therefore marches an eighth of the view's resolution (a quarter of the texels) with 24 samples (half) and draws the middle layer as a shell as well: 5.3 / 8 ≈ 0.7 ms, an estimate to be measured.

**Effort** M to L; design. **Depends on** R334.

### Stage 2 (R338): the world under the clouds

**What it draws.**
- **The clouds' shadow on the ground and on everything else**: a sun-transmittance map through every layer, in two levels round the eye.
  - The near level is 512² at about 16 m, which is 8 km.
  - The far level is 512² at about 128 m, which is 65 km.
  - It is read by the resolve as a factor on the sun or the moon, under both shadow modes, by the traced path's hit shading and by the bounce. The froxels' map today is 128² at 23 m, about 3 km across.
  - The near texel comes from the sun's disc: a cloud 1.5 km up casts a penumbra about 1.5 km × 0.0093 ≈ 14 m wide (this page's arithmetic). The texel resolves the penumbra and wastes nothing finer.
- **Overcast light**: the sky's ambient (its nine harmonics) is taken through the clouds. It is lit by the clouds' own light and dimmed by their transmittance, so a heavy sky makes a flat, dim day, as the [table](#what-makes-a-cloud-dark-or-heavy) says it does.
- **The renderer gains a registration point**: a sun-transmittance map and an ambient scale that any frame pass may fill, so the renderer names no cloud. That is the same shape as `frame_pass.h` and the sky provider.

**Cost** (an estimate, without temporal accumulation): the two maps are 0.5 M texels marched with 8 to 16 samples of the coarse shape, a small fraction of the view's march; R338 measures it. The resolve's read is one bilinear fetch a pixel in a shader that is already register-bound (168 registers, [frame-waits-on-the-card](frame-waits-on-the-card.md#why-the-resolve-holds-a-fifth-of-the-slots)). **Its cost is the registers it adds**, which R338 reads from the driver and states before anything else. The estimate is 0.1 to 0.3 ms at 4K, to be measured as a pair. With no clouds the specialization bit leaves the resolve's pipeline as it is.

**On the vertex path**: the same map read by the cascaded maps' resolve variant, at 256² a level.

**Effort** M; design. **Depends on** R337.

### Stage 3 (R339): into the clouds

**What it draws.**
- Clouds in front of surfaces: a mountain wrapped in low cloud, fog banks on the hills, a valley under stratus seen from above, and the eye inside or above a layer.
- This is R83's "RT tier" remainder, done as a depth-aware march rather than traced bricks. The march ends at the pixel's surface depth from the visibility buffer, at a quarter of the resolution with a depth-aware upsample, behind the froxels.
- Within the froxels' reach (1.5 km) the froxel fill samples the same density, so the near cloud and the far cloud are one field.

**Cost** (an estimate on a scaling, without temporal accumulation):
- From the ground, a surface pixel's ray ends before any layer's base and its texel exits at the slab test, so a view like the forest's costs stage 1's sky share plus that test.
- With the eye in or above a layer, every texel marches. That is about 1.25 ms at 48 samples over the whole view (scaled), **up to about 2.5 ms at 4K with a denser march near the eye** (estimated: twice the samples, a guess at what the near cloud needs).

**On the vertex path**: off. A layer the eye stands in becomes a height fog term in the froxels.

**Effort** L; design. **Depends on** R337.

### Stage 4 (R340): weather that behaves

**What it draws.**
- **The weather map becomes a function of the scene's wind climate.** The same seeded synoptic process that turns the wind turns the cloud: a warm front's sequence from Cs to As to Ns across a day, under a frontal slope of about 1:300, and a cold front's line of storms at the wind's shift.
- **Convection as a population of cells**, born on a seeded space-time lattice. They grow, mature and decay over their lifetimes: fair-weather cumulus for minutes (three simulated clouds 240 m to 1.2 km across were followed for 12 to 24, and smaller ones live shorter); storm cells 30 to 60 minutes; pulse showers 15 minutes; supercells hours. They line up in streets in moderate wind, or form open and closed cells over a warmer sea.
- **Anvils** spread downwind near the tropopause, with mammatus beneath.
- **The day's cycle**: cumulus forming after the morning's heating, and a marine deck that loses its water by day, breaks from its base around noon and forms again by evening. The lifetime distribution and the continental day's timing are owed.
- **Precipitation shafts** in the march and the froxels below a raining cell. They lean by the shear over the drops' fall speed, with virga downwind.
- **Lenticular clouds** standing over the terrain's ridges at λ = 2π M / N.
- **The CPU's function** answers cover, precipitation and visibility at a place for gameplay.

**Cost**: none on the card beyond stages 1 and 3, apart from the shafts' term in the froxel fill. It is estimated by analogy with the plumes' fill at a few hundredths of a millisecond, to be measured. On the CPU a few hundred cells within reach a frame, evaluated in closed form.

**On the vertex path**: the same model, drawn at that tier's stage 1 and 2.

**Effort** L; research then design. **Depends on** R337. It is better after R338, since behaviour is most visible in the light it casts on the ground.

### The stages side by side

| Stage | Row | What the owner sees | 4K cost, full sky, no temporal: every figure an estimate, none measured | With no clouds | Vertex path |
|---|---|---|---|---|---|
| Layers, genera, water | R337 | high, middle and low clouds of their kinds; thin bright sheets and dark heavy storms; shapes with a measured edge | 1.3–2.0 ms, estimated on a scaling (today's layer ≈ 1.25, scaled from 1080p) | 0 | eighth resolution, ~0.7 ms at 1080p, estimated |
| The world under them | R338 | cloud shadows sweeping the ground; an overcast day's flat dim light | 0.1–0.3 ms, estimated; set by the resolve's registers | 0 (specialization bit) | the same map, 256² a level |
| Into them | R339 | clouds in front of mountains, fog banks, flying in and above cloud | stage 1's sky share on the ground; up to ~2.5 ms with the eye in cloud, estimated | 0 | off (height fog) |
| Weather | R340 | fronts arriving, storms that build and rain and die, the day's cumulus, standing wave clouds | ~0 on the card beyond stages 1 and 3, estimated by analogy | 0 | the same model |

## What the owner is asked to decide

1. **Which stage first.** R337 is the foundation of the other three, and it answers "layers" and "darkness and heaviness" directly. R338 is the stage most visible from the forest's ground (shadows and overcast light). R340 is the "behaviours" of the ask. The recommendation is R337, then R338, then R340, with R339 when a scene needs to stand in or above cloud.
2. **Whether the clouds become a capability of their own, with the drawing in `domain/gfx`**, as the sky did in ADR-0048. This would let the path tracer be the reference and take the clouds out of `volumetrics`, which requires the terrain. It needs an ADR. The proposed text is in the batch's hand-back, since no ADR is written tonight.
3. **Whether a temporal option is built at all**, as a tunable that is off, measured against the full march.
4. **Whether the weather follows the wind's climate** (one seeded process for both, recommended) **or has a block of its own**.
5. **The cost ceiling** for stages 1 and 3 together at 4K against the frame's 16.7 ms. This page proposes 2 ms over a full sky, and less than that on the forest's stand, whose sky share has to be measured first.
6. **Hero cloudscapes** (authored or simulated voxel clouds in Guerrilla's 2023 manner) are **not proposed**. Dense voxels at a useful resolution need compression and distance fields before they fit (their page), and the engine stays general purpose. A row can be opened if a game asks for them.

## Not read, and not grounded here

- **Schneider and Vos 2015** ("The real-time volumetric cloudscapes of Horizon Zero Dawn", SIGGRAPH Advances): the slides are a PDF. The fetch tool could not extract them and saved the file to the session's tool-results folder. It was not opened, and no figure from it is used. Only the "under two milliseconds" on PS4 from Guerrilla's own web page is used.
- **Hillaire 2016** (Frostbite's sky, atmosphere and clouds; course notes as PDF; the EA page returned 404), **Högfeldt 2016** (Chalmers thesis, PDF; abstract seen in a search summary only), **Wrenninge et al.** (*Oz*, the octave approximation), Schneider's 2017, 2022 and 2023 slides (PDFs), and **Bohren's** dark-cloud experiment (cited through Davis et al.): **not read**.
- **The ISCCP cloud types**' boundaries of optical depth and cloud-top pressure (Rossow and Schiffer 1999, BAMS; Hahn et al. 2001): the HTML pages show only a diagram. **Not read**; no boundary is used.
- **Wood 2012** (stratocumulus review, *Monthly Weather Review*): HTTP 403, **not read**. The deck's numbers come from one year at one coast (Schween et al.) and one retrieval study (Cadeddu et al.), so a deck's water at other places is owed.
- **Shallow cumulus lifetime distributions** (Zhao and Austin 2005; Heus et al.; Gu et al. 2024; Chen et al., EGU 2024, CC BY 4.0, an abstract with no numbers; the full text of Dawe and Austin 2012): **not read**. Only Maury et al.'s three clouds are used.
- **Wind growing with height above the boundary layer**; **ice water content and crystal size of cirrus**; **snow's fall speed**; **the timing and amplitude of continental cumulus over the day**; **Kelvin–Helmholtz billows**: **not read**, owed to the stage that needs them.

## Sources

| Source | How far read | Licence or terms | What was taken |
|---|---|---|---|
| WMO, *International Cloud Atlas*, 2017 edition, "Levels" and "Cloud classification summary", cloudatlas.wmo.int | read | WMO copyright: copying for personal non-commercial use; facts cited, no text reproduced | the genera by level; table 6's heights by latitude; which genera span levels |
| Davis, Forster, Diner and Mayer, "Toward cloud tomography from space using MISR and MODIS", arXiv 2011.14537 (ar5iv HTML) | read, the first 100,000 of 182,000 characters | arXiv; the licence was not shown on the HTML (numbers from the text, cited) | the δ-Eddington transmittance; g 0.85–0.86; ω ≈ 0.999996 at 645 nm; T at τ 5 of 0.32–0.82; Bohren's τ ≈ 10; 15.82 /km at 645 nm (16.70 at 2,130 nm) for 0.1 g/m³ at r_e 10 µm; the τ 40 and 22 example |
| Stull, *Practical Meteorology* (UBC), via LibreTexts: §6.3, §6.4, §6.6, §6.7, §7.6, §14.1, §17.7 read (§7.6 by the second reader); §11.8 by search summary | as marked | CC BY-NC-SA 4.0: facts and formulas cited; no text, figure or data enters the tree | an open textbook, not a primary. Found since at a primary or a paper that restates it (the rows marked 2026-12-23 below): the streets' spacing, λ = 2πM/N, the fractal dimension 1.35, a drop's largest size, a storm cell's 30 to 60 minutes and that a supercell outlasts an hour. **Still the textbook's alone, no primary opened, and pinning nothing**: a cloud as wide as it is deep, the 1 km of a fair-weather cumulus and the 10 km of a thunderstorm, lognormal sizes and the 800 m, the look of a congestus, a calvus and a capillatus, the cells' 5 to 50 depths and 10 to 100 km, a storm's stem and anvil in kilometres and the 8 to 15 km of its equilibrium level, a pulse storm's 15 minutes and a convective complex's 6 to 12 hours, the 0 to 6 km steering wind, where a storm's rain and virga fall, the example's 30 m/s and 0.0129 /s, 125 m a degree, a surface's dimension as the perimeter's and one, the drops' 9.3 and 11 m/s, the jets' means |
| Banghoff, Sorber, Stensrud, Young and Kumjian 2020, "A 10-year warm-season climatology of horizontal convective rolls and cellular convection in central Oklahoma", *Monthly Weather Review* 148, 21 (par.nsf.gov, record 10167646) | read in part, 2026-12-23 | © 2019 American Meteorological Society | the rolls' spacing over depth, wavelength and heading |
| Sachsperger, Serafin and Grubišić 2015, *Frontiers in Earth Science*, doi 10.3389/feart.2015.00070 | read, 2026-12-23 | CC BY | λ = 2πU/N; an observed 4.4 km |
| EUMeTrain, "Physical Background of Lee Waves" (resources.eumetrain.org) | read, 2026-12-23 | © 2017 EUMeTrain, all rights reserved; facts cited | 5 to 35 km, about 10 on average |
| Rees, Garrett, DeWitt, Bois, Krueger and Riedi 2024, "A global analysis of the fractal properties of clouds revealing anisotropy of turbulence across scales", *Nonlinear Processes in Geophysics* 31, 497–513 | read, the first 100,000 of 138,000 characters, 2026-12-23 | CC BY 4.0 | Lovejoy 1982's 1.35 ± 0.05 and its range; the spread of later studies |
| DeWitt, Garrett, Rees, Bois, Krueger and Ferlay 2024, *ACP* 24, 109–122 | the abstract of its preprint (EGUsphere 2023-943), 2026-12-23 | CC BY 4.0 | areas as a power law, 3 to 3 × 10⁵ km² |
| Loftus and Wordsworth 2021, "The physics of falling raindrops in diverse planetary atmospheres", arXiv 2102.09570 | read, the first 100,000 of 153,000 characters, 2026-12-23 | arXiv's non-exclusive licence | the largest drops observed |
| NSSL, "Severe Weather 101: Thunderstorm Types" (nssl.noaa.gov); NOAA JetStream, "The Jet Stream" (noaa.gov) | read, 2026-12-23 | US government work | storms' lifetimes; the jets' height, season and top speed |
| NWS Spotter's Field Guide, "Thunderstorm life cycle", weather.gov/spotterguide/life | read | US government work | the stages; 30–60 min; 12–18 km deep |
| NCEP, "Cloud motion winds", ftp.emc.ncep.noaa.gov (OSSE pages) | read | US government work | errors by level; cumulus move with the base wind; cirrus may lag the jet-level wind, not conclusively shown |
| Penn State METEO 3, "Warm fronts and stationary fronts" | read | CC BY-NC-SA 4.0: facts cited | the slope about 1:300; Cs → As → Ns over a day or more; lift cm/s against m/s |
| Zhang and Zuidema 2019, *ACP* 19, 14493 | read, the first 100,000 of 152,000 characters | CC BY 4.0 | the deck's diurnal cycle at Ascension; cover 54 % to 42 %; the boundary layer's depth |
| Schween, del Rio, García, Osses, Westbrook and Löhnert 2022, *ACP* 22, 12241 | read, the first 100,000 of 159,000 characters | CC BY 4.0 | the deck's water path by season, its thickness and base, its day and night |
| Cadeddu, Ghate and Mech 2020, *AMT* 13, 1485 | read | CC BY 4.0 | τ = 9 LWP / (5 ρ_w r_e) after Painemal and Zuidema 2011; r_e 10 µm; drizzle above about 150 g/m², rain above about 200 g/m² |
| Maury et al. 2022, *AMT* 15, 335 | read, the first 100,000 of 106,000 characters | CC BY 4.0 | three BOMEX clouds' sizes and lifetimes; base about 550 m; the domain's counts; updrafts |
| Witte, Chuang and Feingold 2014, *ACP* 14, 6729; Dawe and Austin 2012, *ACP* 12, 1101 | abstracts read | CC BY 3.0 | dissipation by precipitation or entrainment; base area against upper area and height |
| NASA Earth Observatory, "Cloudy Earth" (science.nasa.gov) | read | NASA, US government | 67 % cover; <10 % clear skies over ocean, ~30 % over land |
| Cai et al. 2022, "Vertical distributions of aerosol and cloud microphysical properties and the aerosol impact on a continental cumulus cloud based on aircraft measurements from the Loess Plateau of China", *Frontiers in Environmental Science* 9, 808861, doi 10.3389/fenvs.2021.808861 | read, 2026-12-23 | CC BY | one cumulus's water content, droplet numbers and sizes |
| Wikipedia, "Cumulus cloud" | read | CC BY-SA (facts cited to its references; no text) | the 1.25 g/kg, the droplet sizes and numbers and the base heights whose primaries were not opened; nothing is pinned from it |
| Toft, Bowles and Zimmermann, "Optimisations for real-time volumetric cloudscapes", arXiv 1609.05344 | read | arXiv; the licence was not shown | the measured costs by resolution and steps on a GTX 1080 |
| Guerrilla Games, "Nubis Evolved" and "Nubis Cubed" pages; PlayStation blog on Burning Shores; 80.lv interview | read (web pages; the linked slides not read) | © Sony Interactive Entertainment and the publishers; facts cited | under 2 ms on PS4 (2015); voxel clouds, compressed distance fields, dark edges and inner glow; the cost rule; the abandoned per-cloud voxel solve |
| Unreal Engine documentation, "Volumetric Cloud component properties" | read | © Epic Games; facts cited | 0–2 octaves with 0.5 defaults; a 512 shadow map |
