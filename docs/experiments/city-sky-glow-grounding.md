# A city's sky glow, grounded and designed (W203, 2026-12-11)

**Read and designed, nothing built and nothing run.** The Toronto proof of concept found that the night sky over a lit city is black in the engine (its gap G-T28): the sky is the air lit by the sun and the moon, and nothing a scene emits scatters in it. Roadmap row [W203](../roadmap.md#w--the-world-its-streaming-and-the-ground) asks for an artificial-light term in the sky provider's model, grounded in the published sky-glow models. The project's rule is that anything standing for the real world starts from its research ([AGENTS.md](../../AGENTS.md#rules-that-are-reviewed)), so this page reads the measurements and the models first, then designs the term, says where it enters the sky's tables and their double-precision reference ([ADR-0048](../adr/0048-the-sky-is-a-providers-model-drawn-by-the-renderer.md)), what it costs a scene with no lamps (nothing), and proposes two stages ([W350 and W351](../roadmap.md#w--the-world-its-streaming-and-the-ground)). No number here was measured. The engine's own figures are quoted from its code at `5290759e5`; the estimates are worked on this page and say so.

**How the sources are marked.** Each source is marked by how far it was read: **read** (the page or the paper's text, through the fetch tool's account of it), **abstract** (the abstract or the listing page only), **search summary** (the search tool's account of pages it found, used only where named), or **not read**. No PDF was parsed; one fetch saved a PDF to the harness's own folder, which was not opened, and none of its figures is used. A licence or terms line is given for every source in [the list](#sources). Numbers come from the papers' texts; no code or data of any source is used.

## What the engine draws today

The drawing is `domain/gfx/shaders/sky.slang` (the functions every reader shares) and `sky_luts.slang` (the tables' passes), mirrored in double by `domain/gfx/tests/sky_reference.h` ([sky](../subsystems/sky.md), [gfx](../subsystems/gfx.md#the-sky), [renderer](../subsystems/renderer.md#the-sky)):

- **Two lights.** The sky-view table (192 × 108, every frame) and the aerial table (64 × 32 × 32, every frame) march the eye's rays through Rayleigh, Mie and ozone, and add at each step the sun's and the moon's single scattering and Hillaire's multiple-scattering table Ψ_ms (`sky_march`, `sky_light_scattering`, `aerial_main`). Below the horizon the ray meets the planet's ground, which reflects the sun and the moon at the region's albedo (`sky_view_main`).
- **The night's own glow** is one constant above the horizon (`Atmosphere::night_glow`, 1.4, 1.6, 1.9 × 10⁻⁹ sun units a steradian): airglow, zodiacal light and the unresolved stars. Its luminance is 1.58 × 10⁻⁹ sun units a steradian, which at 128,000 lux a sun unit (`gfx::k_sky_sun_lux`) is **202 µcd/m²**, 21.84 magnitudes a square arcsecond by the conversion [below](#units).
- **Everything downstream reads the tables.** The resolve's uncovered pixels and the ray path's (`sky_background`), the path tracer's escaped rays (`sky_environment`), the air in front of a surface (`sky_aerial`), and the frame's sums (`sky_frame_main`: the ambient term's nine harmonics, the ground's radiance, and the exposure rule's meter, which reads the sky's dome).
- **Nothing a scene emits reaches the air.** A lamp (`engine.scene.Lamp`, candela, a cone) and an emissive surface light what they meet in the frame; neither is a source in any table.

So a city scene at 21:30 draws a sky of 202 µcd/m² over its lamps. A measured city centre's clear sky is 50 to 65 times that ([below](#how-bright-a-citys-sky-is)).

## Units

- **Magnitudes a square arcsecond to luminance.** The two atlases read give their natural reference both ways: 21.6 mag/arcsec² is 252 µcd/m² (Cinzano and others 2001, read) and 22.0 is 174 µcd/m² (Falchi and others 2016, by search summary). Both are L = 1.10 × 10⁵ × 10^(−0.4 m) cd/m² to 1%, which this page uses. A meter's reading (an SQM) is the natural sky plus the artificial one; an atlas's ratio is the artificial part over the natural.
- **The engine's sun units.** A radiance of R sun units a steradian is a luminance of 128,000 × Y(R) cd/m², where Y is the Rec. 709 luminance of the three channels (sky.h, `k_sky_sun_lux`; `sky_luminance`). 10 mcd/m² is 7.8 × 10⁻⁸ sun units a steradian.

## How bright a city's sky is

| Where | Clear | Overcast | Source |
|---|---|---|---|
| Natural reference | 174 µcd/m² (22.0) to 252 µcd/m² (21.6) | (clouds darken a dark site) | Falchi 2016 (search summary); Cinzano 2001 (read) |
| Berlin, the centre (0.3 km), zenith | 11.3 mcd/m² | 285 mcd/m² | Jechow, Kyba and Hölker (read) |
| Berlin, 3.3 km | 6.0 | 86.0 | the same |
| Berlin, 10.5 km | 3.6 | 44.8 | the same |
| Berlin, 15 km | 1.9 | 3.8 | the same |
| Berlin, 28 km | 0.67 | 1.8 | the same |
| Berlin, 58.5 km | 0.26 | 1.7 | the same |
| Berlin, the university (inside the city), SQM | darkest 19.3 mag/arcsec² (2.1 mcd/m²) | mean 16.5 (28 mcd/m²) | Kyba and others 2011 (read) |
| Richmond Hill, 20-odd km north of Toronto's centre, 2002, a full moon up | 16.8 to 17.0 mag/arcsec² in a band near R | | the David Dunlap Observatory's page (read) |

What the measurements say, beyond the table:

- **A city centre's clear sky is 50 to 65 times the natural one at the zenith** (Berlin's 11.3 mcd/m² over 174 to 202 µcd/m²), and outwards it halves within the first 3 km, keeps a third of the centre's at 10.5 km and a sixth at 15 km (the transect). The roadmap row's "50 to 100 times" is that range.
- **The sky is brighter towards the horizon.** Jechow, Kyba and Hölker give the ratio of the horizontal illuminance to the zenith luminance (the "Posch ratio"): close to 2π sr on clear nights and close to π sr overcast. A sky of one luminance everywhere gives π; 2π means the dome's mean, weighted by the cosine, is twice its zenith. At Berlin's centre that is 72.6 mlx clear and 790 mlx overcast on the ground from the sky alone.
- **Clouds multiply it.** Overcast was 10.1 times clear inside Berlin and 2.8 times at 32 km (Kyba 2011), 25.2 times at the centre on the transect, and over 44 sites worldwide overcast ranged from a third darker to almost 18 times brighter than clear, brighter as the city is approached (Kyba 2015, search summary).
- **Colour.** On clear nights the zenith's correlated colour temperature was 3,400 to 4,100 K, highest at the centre; overcast 2,100 to 3,200 K, lower by 700 to 1,700 K (Jechow and others). Clouds raised Berlin's red channel 17.6 times (Kyba 2012, search summary: the press account rounds it to 18, with 7 for blue). The clear sky is bluer than its lamps because the air scatters blue more (Rayleigh's λ⁻⁴: 450 nm about three times 589 nm, Luginbuhl and others 2009, read); clouds return the red that would have left. The Toronto spectrum of 2002 shows sodium's lines and its broad wings filling 550 to 650 nm and mercury's lines: a high-pressure sodium city then, with a rise to the blue the page puts down to the air.
- **It moves through the night.** Over three weeks of overcast nights in Berlin the sky fell from 15.95 to 16.55 mag/arcsec² from evening to the small hours, about 40% (Kyba 2011).

## The published models and what each needs

| Model | What it is | What it needs | What it gives | For the engine |
|---|---|---|---|---|
| **Walker's law** (Walker 1977; read through Luginbuhl 2009 and the search summaries) | Empirical: the glow seen towards a city goes as its population times its distance to the −2.5 | A population, a distance | The glow at one elevation (45°) towards a city some tens of km away | A distant town's dome on the horizon, roughly; nothing over the eye |
| **Garstang** (1986, 1989, 1991; read through Cinzano 2001, Luginbuhl 2009 and the 2025 paper) | Physical: Rayleigh and aerosol scattering of the light a city sends up, with extinction along every path and the Earth's curvature | The city's luminous emittance and its **emission function** (the share sent straight up, F, the ground's reflectance, G), the aerosol's clarity, the scale heights | The radiance of any direction of the sky from any place | The model to follow: it is the engine's own air lit from below |
| **The world atlases** (Cinzano, Falchi and Elvidge 2001, read; Falchi and others 2016, abstract and search summary) | Garstang's propagation summed over every satellite-measured source round each place | Satellite radiances calibrated to emittance, an average emission function, a clean air (Cinzano's: clarity K = 1, a vertical extinction of 0.33 mag, τ = 0.3) | The zenith's artificial brightness at sea level, as a ratio to the natural sky, for every square kilometre | **A scene's number**: a place's zenith glow is read off an atlas, and the 2016 atlas over-estimated clear skies by about 25% against meters (Kyba 2015, search summary) |
| **Kocifaj's model and SkyGlow** (2007 onwards; abstract fragments) | Radiative transfer with extended sources and a cloud layer | The sources' extent, the observer's distance, the cloud base | The sky's radiance under clear and overcast skies; extended sources differ from points when the source's size, the distance and the cloud's height are alike | The overcast case, later; the 2025 paper takes its kernels from it (aerosol optical depth 0.1 at 550 nm, molecular scale height 8 km, cloud base 1 km) |
| **Linear superposition** (Bará and Lima 2018, abstract; Bará and Falchi 2020, search summary; Duriscoe and others 2018, abstract) | The sky's artificial brightness at a place is a weighted sum of the emissions round it, the weights a point-spread function of distance | Each source's emission and its distance | A fast map; Duriscoe's model is calibrated to all-sky photometry in clear, low-aerosol air | **Linearity is what the engine uses**: the glow is the response to a unit emission times the emission |

**Garstang's emission function** (as the 2025 paper writes his parameterization, read):

RAD(θ) = GLE × [2 G (1 − F) cos θ + 0.554 F θ⁴] / (2π cos θ)

the upward radiance a ground of luminous emittance GLE (lumens a square metre) sends at zenith angle θ (radians). The first term is the light that reached the ground reflected as a Lambertian surface of reflectance G, the second the light the fittings send straight up, rising as θ⁴ towards the horizon. Reasonable values: G 0.10 to 0.20, F 0.05 to 0.25; the atlases' average city is G = F = 0.15 (Cinzano and Díaz Castro 1998, Cinzano 2000, both by search summary). **Checked here** (derived): the reflected term carries G (1 − F) GLE upwards, and the direct term 0.554 F GLE ∫₀^{π/2} θ⁴ sin θ dθ = 0.554 × 1.8040 F GLE = 0.9994 F GLE, so 0.554 is the normalization that makes F the share of the emitted flux sent straight up. At G = F = 0.15 a city sends 27.75% of its light upwards. Luginbuhl and others (2009) give the same split for a typical community, 10% straight up and 90% × 0.15 = 13.5% reflected, and say the light sent up near the horizontal is the larger part of the glow: per lumen it makes 6 to 160 times the glow of reflected light at 50 to 200 km. The direct term's radiance grows without bound at the horizon (its flux does not), so its last degrees, which a city's own buildings block, are the least certain part of the emission.

**How large an emittance is.** One city inventory gives about 1,000 to 1,200 lm a person of outdoor lighting (Flagstaff, Luginbuhl and others 2009, by search summary only); a satellite calibration in the 2025 paper finds about 1.16 lm/m² on a lit bridge's pixel and a detection floor of about 0.03 lm/m². Street lighting is the largest single source of Berlin's upward light, 31.6% (Kuechly and others 2012, search summary).

### A thin-air estimate against Berlin (derived here)

For a ground that is an infinite Lambertian emitter of radiance L_g under air thin enough that nothing is lost, the light arriving at any point from below is the same in every upward direction, and the zenith's in-scattered radiance is L_g times the column's scattering optical depth times the share of each scatterer's phase function in the backward hemisphere. Rayleigh's phase is symmetric about 90°, so its share is exactly ½; a forward-peaked aerosol (the engine's g = 0.76 at a turbidity of 2) sends back of the order of a tenth. With the engine's air at a turbidity of 2 (Rayleigh τ = 0.0136 × 8 = 0.108 at 550 nm; aerosol scattering about 0.097) that is L_zenith ≈ (0.054 + 0.01) L_g ≈ 0.06 L_g. **Berlin's 11.3 mcd/m² needs L_g ≈ 0.18 cd/m²** from reflection alone, an upward reflected exitance of 0.56 lm/m², and at G (1 − F) = 0.1275 a GLE of about 4.4 lm/m²: 1,100 lm a person at 4,000 people a square kilometre (an assumed density). The direct term adds to the reflected one, so the emittance needed is lower. The order is right; the estimate ignores the longer paths towards the horizon, the city's finite size against Rayleigh's 8 km scale height, and the higher orders. It is the check the reference's first case repeats with all of them in ([below](#cases)).

## The model recommended

**Garstang's physics in the engine's own air, driven by a measured number.** The term is the sky's air lit from below by a lit region: a disc of radius R round the scene's origin whose ground sends up Garstang's emission function, scattered towards the eye by the same Rayleigh, Mie and ozone the sun's light meets (single scattering with the real phase functions, the higher orders by Hillaire's isotropic series as Ψ_ms does for the sun), attenuated along every path by the same transmittance table. Because the whole term is linear in the emission, the tables compute the response to a unit emission and scale it; so a scene may give the **result** it wants, the clear sky's artificial zenith luminance at its centre (an atlas's or a meter's figure, the most reliable number a place has, since the models' absolute calibration is the least certain part: the 2025 paper's scale constant spans a factor of 2.7, and the 2016 atlas read 25% high), and the shape follows from the physics: the brightening to the horizon, the colour the air gives the lamps' light, the fall with the eye's height, and the air in front of distant buildings glowing.

**Its inputs**, a new optional block of the sky entry (`engine.scene.Sky.glow`, version 5 of the block; absent, nothing changes):

| Field | Meaning | Default and range | Grounded in |
|---|---|---|---|
| `zenith_mcd_m2` | The clear sky's **artificial** zenith luminance at the scene's centre at the ground: a meter's reading less the natural sky, or an atlas's ratio times its reference | required, (0, 1,000] | Berlin's centre 11.3; the atlases |
| `radius_km` | The lit region round the scene's origin | 10, [0.5, 200] | the Berlin transect keeps a third of the centre's glow at 10.5 km |
| `uplight` | F, the share of the emitted light the fittings send straight up | 0.15, [0, 0.5] | Garstang's average city; 0.10 for Luginbuhl's typical community; near 0.03 for a shielded one |
| `reflectance` | G, the lit ground's reflectance | 0.15, [0, 1] | the same sources |
| `color` | the light's colour as it leaves the ground, linear Rec. 709, taken to luminance 1, as a lamp's | absent: a 4,000 K white | a white LED city; about 2,100 K for high-pressure sodium |

The provider's model (`domain/sky`) reads and checks it; nothing below a host names Earth. The emission's **time** is the provider's too: the lights are on when the sun is below the elevation at which the engine's own clear sky gives the level ground 16 lux (photocontrols turn on at about 1.5 foot-candles, 16 lux, and off at 1.5 times that, by utilities' specifications citing ANSI C136.10, search summary; the standard itself was not read), with a ramp of a degree. That elevation is not tuned by eye: the night computes it once from `sky_reference.h`'s frame sums and pins it in `domain/sky` with the measurement on this page. The night's decline (about 40% in Berlin, overcast) is left out of stage 1 and is an [owner's question](#the-owners-questions).

### How a scene's lamps and emission would set it

The roadmap row asks for the term "set by the scene or found from its lamps and emission". Both are written here; the declared number is recommended first, because **a city scene's own lamps are a small part of its sky**. The Berlin transect falls by half within 3 km of the centre and keeps a third of the centre's glow at 10 km, so most of a centre's zenith comes from kilometres of city round it that no scene of a few blocks carries.

- **Declared** (stage 1, W350): `zenith_mcd_m2` as above. Toronto's centre has no value read here: the 2002 spectrum was taken 20-odd km out under a full moon, and the 2016 atlas's value for the place was not read. A scene author takes the atlas's ratio or a meter's reading; until then Berlin's 11.3 mcd/m² is a large European centre's measured clear zenith, and a stand-in.
- **Found from the lamps and emission** (stage 2, W351): the load sums what the scene's own lights send up. A lamp of intensity I candela sends 4πI lumens if a point, and for a spot the integral of glTF's cone falloff over its cone (`engine.scene.Lamp`'s `inner_cone_deg` and `outer_cone_deg`); the part above the horizontal is its F, the part below lights the ground, which reflects G of it (the scene's ground albedo where the lamp's light lands, or `reflectance`). An emissive surface of radiance L and area A sends π L A lumens if Lambertian, half of a vertical window's above the horizontal. The sum over the scene's footprint is a GLE and an F of the scene's own, which gives the emission directly (no zenith target). It is reported at every load beside the declared value ("the scene's own lights would give the zenith x mcd/m²; the scene declares y"), and used by itself only when a scene asks for it (`from_lamps`): a village, a camp, a lit ship, where the scene is the region.

## Where it enters the sky file and its reference

ADR-0048 keeps the drawing in one place with three readers that must agree, and holds it to a double-precision mirror; a scene that names no sky draws exactly what it drew. The glow keeps both by entering **only the tables' passes**, the way Ψ_ms does: built in `sky_luts.slang`, read through the tables every reader already reads.

1. **`gfx::SkyGlow`** (new, `domain/gfx/include/domain/gfx/sky.h`, about 48 bytes, a size-table entry): the emission's colour and the zenith target in sun units a steradian, the disc's radius, F, G, the reference height the target is held at, and the address of a small table. It is **not** a field of `SkyParams`: it reaches the passes in their push block (`SkyPush { params; glow; }`, zero when the scene has none). So `SkyParams` keeps its 1,008 bytes and `sky.slang` does not change, and **neither does any module that includes it**: the resolve's sixteen large modules, the ray path and the path tracer are not recompiled for it (a change to `sky.slang` would cost the night the resolve's 35-minute rebuild).
2. **A new entry point, `glow_main`, in `sky_luts.slang`**, every frame and only when the glow's address is nonzero. The first stage keeps the eye at the disc's centre, so the glow has no azimuth: one row per elevation of the sky-view table's own parameterization (108, through `sky_view_direction` at the eye's height) and one per elevation and slice of the aerial table (32 × 32). For each it marches the eye's ray as `sky_march` does and adds at each step the scattered light from below: an inner quadrature of 64 upward directions, stratified by the emission's flux (θ⁵ for the direct term, cosine for the reflected), each traced back to its ground point, counted only inside the disc, carried up by the transmittance table, and turned towards the eye by `sky_phase_rayleigh` and `sky_phase_mie`. The higher orders follow Hillaire's isotropic series with the same f_ms the multiscatter pass sums. Below the horizon the row adds the emitter itself where the ray meets the ground inside the disc (a city seen from above as a glowing carpet). Then the rows are scaled so that the zenith row at the reference height (the tables' least, 10 m) equals the target, which is the linearity above.
3. **Two added lines in existing passes.** `sky_view_main` adds the texel's elevation row after its ground term, and `aerial_main` adds the slice's row before each write, each behind the uniform test of the glow's address. With no glow they run exactly today's instructions in today's order, so the tables are today's bytes.
4. **Everything else follows by itself.** The resolve's sky pixels, the ray path's and the path tracer's escaped rays read the sky-view table; the air in front of a surface reads the aerial table; `sky_frame_main` projects the sky-view table into the ambient term, so the glow lights the city's surfaces from above (Berlin's 72.6 mlx), raises the ground's radiance by the glow's level irradiance, and enters the exposure rule's meter through the dome. The stars are drawn over a brighter background and are lost by contrast, as they are.
5. **The reference.** `sky_reference.h` already mirrors `sky_luts.slang`'s tables (its header says so). It gains the same `SkyGlow` read from the block, `build_glow`'s rows in double, and the two added terms in `build_sky_view` and `build_aerial`, written in the same commit as the shader; the sky test holds the GPU's rows and tables to it.
6. **The provider and the renderer.** `scene_gen::SkyOps` gains a `glow` function (the declared model, or null for a provider that has none) and `SkyState` the lights' on-share at the time; `systems/renderer`'s `SkyPass` makes the table's buffer only when the provider has a glow, creates `glow_main`'s pipeline beside the other five, dispatches it before `sky_view_main`, and passes the push block (16 bytes in place of 8, for all six pipelines).

**What a later stage changes.** With the eye off the disc's centre, or towns at a distance and bearing (W351), the glow gains an azimuth: the rows become a table of their own at a lower resolution than the sky view (the glow is smooth), still built every frame and read the same way.

## What it costs

- **A scene with no sky:** nothing, as today: there are no tables.
- **A scene with a sky and no glow (every scene in the tree, and a city with no glow block):** no pass is dispatched, no buffer made, the push block's second word is zero, and two uniform branches are not taken (in 20,736 and 2,048 threads of two per-frame passes). `sky.slang` is unchanged, so the resolve, the ray path and the path tracer are the same SPIR-V; the tables are the same bytes. Nothing per pixel.
- **A scene with a glow** (estimated, not measured): `glow_main` takes about 0.35 million samples a frame (108 rows of 32 steps and 1,024 rows-and-slices of 2 sub-steps, each step 64 directions with a transmittance read), tens of microseconds on a large card; its table is 18 KB; the per-pixel readers pay nothing, since they read the tables they read today. The first stage's night measures the pass's GPU time on the fixture at 3840 × 2160 and on the vertex path's tier.

## What it will look like at the scene's exposure (derived here)

The Toronto stage is exposed at a fixed EV100 of 7, the photographic table's brightly lit street (gap G-T30). The engine's display value for a luminance L is L π / (2.5 × 2^EV) (`sky_frame_main`), shown through the 1/2.2 power (sky.h). At EV 7:

| Sky | Luminance | Display level of 255 |
|---|---|---|
| The engine's natural night today | 202 µcd/m² | 0.7 |
| Berlin's centre, clear | 11.3 mcd/m² | 4 |
| Berlin's centre, overcast | 285 mcd/m² | 18 |

At EV 5 (the stage's two stops brighter set) the clear centre is 8 of 255 and the overcast 33. **So the term alone will not make the gap's "orange-grey" sky at a street exposure.** A clear city sky at the exposure that shows its pavement is a few levels above black, which is what a photograph at that exposure shows; the orange-grey sky of a city is the overcast one (10 to 25 times brighter and redder), or a long exposure. Clouds are the volumetrics' far-field layer ([clouds-grounding](clouds-grounding.md)), lit today from the sky's tables above them; lighting their undersides from the lit region below is the second stage's last part, after the clouds' own stage is chosen.

## Cases

The first stage's cases, to be written with it (a case checks a count or a bound, never a wall clock):

- **No glow, the same bytes**: the sky-view and aerial tables built with no glow block hashed against the same tables built with a block of zero emission (one is today's code path, the other the added term multiplying nothing) — and the reference's tables against the shader's to today's tolerances, unchanged.
- **The GPU against the reference**: `glow_main`'s rows and the glowing tables against `build_glow` and the reference's tables, to tolerances the night measures and states.
- **Linearity and colour**: twice the target twice every row to an ulp of the scale; an emission of red only leaves green and blue at zero.
- **The reference against thin air**: with the air's coefficients scaled by 10⁻³, an infinite disc and F = 0, the reference's zenith row within 1% of the closed form above (L_g × the column's scattering depth × the backward share, Rayleigh's ½ exactly, the aerosol's by quadrature).
- **The higher orders**: the reference's series against a brute-force second and third order at low resolution, the difference stated.
- **The shape**: the reference's Posch ratio (the level irradiance from the dome over the zenith radiance) for a 15 km city at a turbidity of 2 printed and pinned, and written on this page beside Berlin's measured 2π sr clear.
- **The switch**: the sun elevation at which the reference's frame sums give 16 lux on the level, pinned in `domain/sky`; the provider's on-share 0 above it and 1 a degree below.
- **The ambient and the meter**: the frame's ground radiance and metered lux with a glow exceed those without by the glow's level irradiance, to the reference's tolerance.

## The stages

- **W350, the declared glow** (M, design): the block, the provider's model and switch, `gfx::SkyGlow`, `glow_main` with the eye at the disc's centre, the two added lines, the reference, the cases above, and the pages (sky, gfx, renderer, scene schema). Depends on the owner's answers below.
- **W351, the glow found and placed** (M, design): the scene's own lamps and emissive surfaces summed into an emittance and an F at the load and reported beside the declared value (used alone under `from_lamps`); the eye off the disc's centre and towns by distance and bearing as further discs (the glow gains an azimuth, Walker's law as the check on a distant dome's fall); and, once the clouds' stage is chosen, the region's emission lighting the cloud layer from below. Depends on W350.

## The owner's questions

1. **What a scene gives: the zenith's measured glow, the emission, or both?** Recommended: the zenith glow (`zenith_mcd_m2`), since a place's measured or atlas number is the most reliable figure there is, and the emission is what the models are least sure of; the emission found from the lamps comes in W351 as a report and as the form for a scene that is its own region.
2. **The first stage symmetric about the eye.** Recommended: yes. A city scene's eye moves a few kilometres inside a lit region of ten or more, and the symmetric rows are a small table where an azimuth needs a second one of their own; the off-centre eye and distant towns are W351's.
3. **The lights on by the sun's height, with no decline through the night.** Recommended: on at the engine's own 16 lux, nothing more in stage 1. A decline (about 40% by the small hours in Berlin, overcast) would be a second number of the block, if a scene's night is long enough to show it.
4. **The overcast city's sky** is where the gap's orange-grey is, and needs the clouds lit from below. Recommended: after the clouds' first stage (R337) is chosen, as W351's last part; until then a clear city sky is a few levels above black at a street exposure, as a photograph is.
5. **Toronto's value.** Recommended: the Toronto scene author reads the 2016 atlas's ratio for the scene's place (or a meter's reading on a clear night) and writes it; Berlin's 11.3 mcd/m² is not Toronto's and is only a stand-in.

**The owner's answers (2026-12-14).** 1: the glow is "a function of clouds, humidity, and ambient light": on a clear night the moisture and particulate in the air lit by the ground's street lights, screens and signs, under cloud the clouds lit by the bright ground as well, approximated cheaply and realistically (W351); the declared figure stays as "a lower cost simpler option, or to cover the average from currently culled areas" (W350). 2: yes for a first stage, the area's light averaged and applied uniformly, direction later. 3: not one rule for the scene: switching is a parameter of each light (always on, by the light level, by the clock; roadmap R399). 4: after more realistic clouds. 5: the atlas.

## Sources

Each with how far it was read, its licence or terms, and what was taken. No source's code or data is used; every number below is from a paper's or a page's text.

- **Cinzano, Falchi and Elvidge 2001**, "The first world atlas of the artificial night sky brightness", MNRAS 328, 689 (arXiv astro-ph/0108052). **Read** (the HTML rendering of the text). arXiv's distribution licence. Taken: Garstang's propagation with Rayleigh and aerosol scattering, extinction and curvature, third and higher orders neglected; K = 1, 0.33 mag, τ = 0.3, 26 km visibility; the natural 21.6 mag/arcsec² = 252 µcd/m²; the ratio classes; cloud-free composites only.
- **Falchi and others 2016**, "The new world atlas of artificial night sky brightness", Science Advances 2, e1600377 (arXiv 1609.01041). **Abstract** and **search summary** (the text was refused or would not render). Licence not read. Taken: the natural 22.0 mag/arcsec² = 174 µcd/m²; twofold classes; the top class past 7,130 µcd/m².
- **"Multi-faceted light pollution modelling and its application to the decline of artificial illuminance in France"** (arXiv 2510.02977, 2025). **Read** (HTML). arXiv's perpetual non-exclusive licence. Taken: Garstang's emission function as written above, G and F's ranges, G = 0.15, the scale constant's calibration (260 to 714 nW/(sr·cm²) per lm/m²), 1.16 lm/m² and the 0.03 lm/m² floor; SkyGlow's kernels' inputs.
- **Luginbuhl, Walker and Wainscoat 2009**, "Lighting and astronomy", Physics Today 62(12), 32. **Read**. AIP's copyright; facts only. Taken: Walker's −2.5; 10% straight up and 15% reflectance; near-horizontal light 6 to 160 times the glow of reflected light; the uplight table; λ⁻⁴ and the CCT advice.
- **Kyba, Ruhtz, Fischer and Hölker 2011**, "Cloud coverage acts as an amplifier for ecological light pollution in urban ecosystems", PLoS ONE 6(3), e17307. **Read**. CC BY. Taken: 19.3 and 16.5 mag/arcsec² in Berlin, 10.1 and 2.8 times, 21.2 rural, the night's fall 15.95 to 16.55.
- **Jechow, Kyba and Hölker**, "Mapping the brightness and color of urban to rural skyglow with all-sky photometry", JQSRT (arXiv 2202.08258; measured March 2017). **Read** (HTML). Licence not stated in what was read. Taken: the transect's table, 72.6 and 790 mlx, 25.2 times, the Posch ratio near 2π and π, the CCTs.
- **Kyba and others 2012**, "Red is the new black", MNRAS 425, 701. **Search summary**. Licence not read. Taken: red 17.6 times under clouds (the press release's 18 and 7).
- **Kyba and others 2015**, "Worldwide variations in artificial skyglow", Scientific Reports 5, 8409. **Search summary**. Licence not read. Taken: 44 sites, overcast from a third darker to almost 18 times brighter, the atlas about 25% high.
- **The David Dunlap Observatory's Toronto sky spectrum page** (University of Toronto, measured by York University, 2002). **Read**. No licence notice. Taken: 16.8 to 17.0 and 18.4 mag/arcsec², the full moon, the sodium and mercury lines.
- **Kocifaj 2007**, "Light-pollution model for cloudy and cloudless night skies with ground-based light sources", Applied Optics 46, 3013. **Abstract** fragments through the search tool. Taken: what the model covers; no number.
- **Bará and Lima 2018**, "Photons without borders", International Journal of Sustainable Lighting 20(2) (arXiv 1809.05376). **Abstract**. arXiv's licence. Taken: the weighted-sum framing; no number. Bará and Falchi 2020 (arXiv 2008.09928) and Duriscoe and others 2018 (JQSRT 214, 133): **search summary**; no number.
- **Kuechly and others 2012**, Remote Sensing of Environment (Berlin aerial survey). **Search summary**. Taken: streets 31.6% of the zenith-directed light.
- **Flagstaff's inventory** (Luginbuhl and others 2009, the DTIC copy). **Search summary** only; the per-person figure is given as such.
- **Photocontrol specifications citing ANSI C136.10** (a city utility's and manufacturers'). **Search summary**. Taken: on at about 1.5 fc, off at 1.5 times; ANSI C136.10 itself **not read**.

### Not read and not grounded here

Garstang's own papers (1986, 1989, 1991), Walker 1977 and Treanor 1973 (their constants are not used), ILLUMINA (Aubé) and its multiple scattering among buildings, the 2016 atlas's full text (its emission function's parameters, its value for Toronto), Duriscoe's point-spread form, a measured lumens-per-person figure for a Canadian or European city, and the decline of the glow through a clear night. None of their figures is used.
