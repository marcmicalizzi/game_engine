# Mist and fog, grounded

2026-12-23, roadmap R466. What a morning's mist and a valley's fog are made of — how much water hangs in the air, in droplets of what size, how far one sees through it, how deep it lies and where — read before the [volumetrics](../subsystems/volumetrics.md#water-fog) capability was given a water fog a scene can ask for. **Nothing on this page was measured here**: no picture has been drawn and no frame timed. It says what the sources say, what the engine takes from them, and what is still **waiting** because no source that could be read and used gave it.

## What the engine takes

| Number | Value | From |
|---|---|---|
| Extinction from water and droplet size | σ = 3 W / (ρ d): **σ = 3 W / d per metre** with W in g/m³ and the effective diameter d in µm | the large-droplet limit, [below](#extinction-from-the-water) |
| Default water content W | 0.05 g/m³: with the droplet below, 365 m of visibility, a fog | inside the event medians 0.002–0.096 (S1) |
| Default effective diameter d | 14 µm | inside 10–20 µm (S1); the diameter at which the formula agrees with S2's fit at 1 km |
| Phase | Henyey–Greenstein, g = 0.86 | S5 |
| Single-scattering albedo | 1: a droplet takes no visible light out | a choice of the model's, no source read behind it; the measured value is **waiting** |
| Scale height above the fog's top layer | 15 m by default, a twentieth of the density 45 m up | the tops of thin fogs, 10–50 m and up to 75 m (S3) |
| Depth held at full density | 0 by default; tens of metres for a developed radiation fog, 200–300 m for a valley's | S3, S6 |
| Reach a pooled fog looks for the low ground over | 400 m by default | a choice of the engine's, no source read behind it |
| Light scattered more than once | 0.35 of what a droplet scatters, sent evenly every way | the tree's own constant (`k_dust_multiple`), no source read behind it; taken out of the single scattering here, so the total is the albedo's ([volumetrics](../subsystems/volumetrics.md#water-fog)) |
| Visibility | the distance at which 2% of the contrast is left, 3.912 / σ | the tree's one definition (`k_visibility_contrast`), [below](#visibility) |

## The names

**The line between fog and mist is a visibility of 1 km** (S2, which counts a stretch of its record as fog when more than half of its visibilities are under 1,000 m, Section 3.2). S2 gives the fog's side of the line; that the air past it is called mist is this page's use of the word, with no source read for it. The engine has one block for both, one medium at two densities.

## Extinction from the water

A droplet much larger than the wavelength takes out twice its cross-section, so a cloud of droplets with liquid water content W and effective radius r takes out

    σ = 3 W / (2 ρ r) = 3 W / (ρ d)

S7 gives the left form as its large-size limit (its Eq. 42, β/W = 3 / (2 ρ r)), S8 the same as an optical depth, and S9 uses the extinction efficiency of 2 it rests on. With W in g/m³ and d in µm the powers of ten cancel and σ is 3 W / d per metre. S7's own fits stop at a radius of 2.5 µm; the engine refuses a diameter under 2 µm and over 100.

**Held against a fit to observations.** S2's Eq. B1 inverts Gultepe et al. 2006 (their Eq. 6; the paper itself was not opened) as W = 0.0187 · (V / 1000)^−1.041, V in metres and W in g/m³. At the default 14 µm, with V the 2% distance:

| W, g/m³ | σ, /m | V at 2% | S2's fit |
|---|---|---|---|
| 0.01 | 0.00214 | 1,826 m | 1,824 m |
| 0.0187 | 0.00401 | 976 m | 1,000 m |
| 0.05 | 0.01071 | 365 m | 389 m |
| 0.1 | 0.02143 | 183 m | 200 m |
| 0.2 | 0.04286 | 91 m | 103 m |
| 0.5 | 0.10714 | 37 m | 43 m |

The middle two columns are arithmetic on the formula, the last on the fit. They agree within 15% over the whole range of fogs. Which contrast the fit's V was read at is **not known** here, so the agreement says the size is right and not that 2% is.

**The denser the fog, the larger its droplets have to be for the fit to hold** (14.3 µm at 1 km, 15.3 at 200 m), which a scene can say and the default does not.

## Visibility

Visibility is ln(1 / ε) / σ for a contrast threshold ε. The tree has used ε = 0.02 (3.912 / σ) since the dust haze, and so does the fog: one number, `visibility_m`, whatever the medium. The 2% is the tree's own convention, taken here as it stood and not from a source read for this page. **Which threshold a weather report's visibility is read at is waiting**: no source read for this page says. A scene matched to a reported visibility may therefore be out by a constant factor.

## How much water, how large the droplets

- **Continental radiation fog** (S1, 42 events): water content typically 0.01–0.5 g/m³ in the studies it reviews, event medians 0.002–0.096 (the page prints g cm⁻³ there, which cannot be meant); droplet number typically 10–500 per cm³, medians 5–200; effective diameter typically 10–20 µm, medians 8–22 µm; the size distribution has one mode near 11 µm or, in 13 of the 42, two at about 11 and 22 µm. Visibility falls from 1,000 to 200 m in about 30 minutes as one forms.
- **Thin fog** (S1): a median of 0.010 g/m³ and about 37 droplets per cm³.
- **Sea fog** (S10, one Yellow Sea event): water content 0.057 g/m³ in the mean, 0.172 at most; number 64 per cm³ in the mean; mean radius 4.0 µm (1.9–6.7). Droplets over 5 µm carry about 93% of the water and 76% of the extinction.
- **Radiation fog by radiometer** (S9): effective radius about 10 µm by day, water path about 22 g/m² in the median, optical depth 3.1–3.3 in the mean, over layers about 80 m deep in the mean.

## How it is stacked

**Two shapes, and they are opposites** (S3, profiles through fog layers):

- **A thin, stable fog** — typically 10–50 m deep, tops seen at 30 and 45–75 m — has **its most water at the ground, 0.1–0.2 g/m³, falling with height**. An exponential of height is a fair picture of it.
- **A developed, well-mixed fog** — tops at 100–255 m — has **water rising with height**, near the rate a rising parcel condenses it, then falling sharply over the last metres (one event rose to 215 m under a top at 255). S2's conceptual model is this shape, W linear in height over its adiabatic layer.

The engine draws the first. For the second it has a layer of constant density (`depth_m`) under the same exponential, which gives it a depth and a top and **not** the rise; the rise is not built.

## How deep it lies, and where

| Kind | Depth | From |
|---|---|---|
| Thin radiation fog | 10–50 m; 15, 50 and 60 m in a shallow valley 10 km across with hills 30–40 m high | S3, S11 |
| Developed radiation fog | 100–255 m; about 200 m in another study's case | S3, S2 |
| Fog and cold air in a basin | a cold pool 200–300 m deep, the basin's deep fog about 300 m, radiation fog in it a few tens of metres | S6 |
| Sea (advection) fog | grew from 20 to 380 m in a simulation whose observed cloud tops stood near 300 and 400 m; about 200 m observed, and over 300 m simulated, in another | S12, S13 |

**Why a fog pools.** Cold air drains downslope in a sheet metres to tens of metres deep and collects (S6), and the fog forms in what collected. Its top is then set by the pool and not by the ground under it: a hill inside the pool stands out of it. That is the property the engine keys on — how far a place stands above the low ground round it — and it needs only the terrain's heights and, where there is water, its level.

**The horizontal scale of its unevenness.** S11 filmed a fog 15 m deep sloshing with a period of about 30 minutes and a horizontal scale of a few hundred metres. That is the only figure read here, and it is of waves in a fog's top, not of the patchiness of its water. The noise's default cell of 300 m is taken from it; its strength is **waiting**, so its default is 0.

## The phase function

Water droplets of this size scatter very strongly forward; S5 states an asymmetry of about 0.86 for marine liquid clouds, tying it to no wavelength or radius. The engine uses one Henyey–Greenstein lobe at that g, and sends 0.35 of the light evenly every way in place of the scattering it does not follow, which takes the mean cosine of what leaves to 0.56. One lobe leaves out the fogbow, the glory and a forward peak narrower than its own: this page's own statement, **not sourced for this row**, and no figure, default or test rests on it. A two-lobe phase is **waiting** for a source whose terms allow its use.

**Light scattered more than once is not in its place.** The 0.35 was first added to the sun's beam, which sent out more than a droplet met; taken out of the beam it sends out no more, and part of what went was not excess but the stand-in for light scattered again. This row's own estimates by hand, with no source behind them and nothing measured: over the whole of the default layer, with every scattering sent on evenly and a mean chance of 0.775 of leaving the layer after each (a level one of optical depth 0.161), per unit of sun:

| The sun | Taken from the beam, sent out now | Sent out with the share added | With every later scattering followed |
|---|---|---|---|
| overhead | 0.148 | 0.204 | 0.192 |
| 53° up | 0.182 | 0.251 | 0.235 |
| 10° up | 0.604 | 0.893 | 0.779 |

So the default fog's sunlit part is about 23% too dark now, where it was 6 to 15% too bright. The look is to be judged on a built picture before any default is chosen ([volumetrics](../subsystems/volumetrics.md#water-fog)).

## Waiting

- How far a droplet's single-scattering albedo is under 1 in the visible: no page opened gave a figure.
- What stands for the light scattered more than once in a fog (above): an estimate by hand and a constant, no source read for either.
- A two-lobe phase (above).
- The contrast threshold a reported visibility is read at (above).
- The strength and the horizontal scale of a fog's patchiness.
- The top of the fog that fills a large valley as measured from the valley's floor: one weather service's page opened with its title and no figures.

## Sources

How far each was read, and its terms as its page states them.

| | Source | Read | Terms |
|---|---|---|---|
| S1 | Mazoyer, Burnet and Denjean 2022, *Atmos. Chem. Phys.* 22, 11305 | the text to within its last pages; its tables are pictures and were not read | CC BY 4.0 |
| S2 | Toledo et al. 2021, *Atmos. Chem. Phys.* 21, 13099 | the text and Appendix B | CC BY 4.0 |
| S3 | Costabloz et al. 2025, "Vertical profiles of liquid water content in fog layers during the SOFOG3D experiment", *Atmos. Chem. Phys.* 25, 6539 | the text to within its last pages | CC BY 4.0 |
| S5 | *Atmos. Meas. Tech.* 19, 935 (2026) | Section 2.2 | CC BY 4.0 |
| S6 | *Atmosphere* 2021, 12, 712 (fog and topography in the Pannonian Basin) | the text | CC BY 4.0 |
| S7 | *Atmosphere* 2021, 12, 89 (parametrizations of cloud optical properties) | the text; its figures were not read | CC BY 4.0 |
| S8 | *Climate* 2022, 10, 61 (its Appendix A has the optical depth) | the text and its appendices | CC BY 4.0 |
| S9 | *Remote Sensing* 2026, 18, 3306 (water path and optical depth of radiation fog) | the first half | CC BY |
| S10 | *Atmosphere* 2020, 11, 413 (a Yellow Sea fog) | the text | CC BY 4.0 |
| S11 | *Atmosphere* 2020, 11, 240 (thermal imagery of fog) | the text | CC BY 4.0 |
| S12 | *Atmos. Chem. Phys.* 24, 6809 (2024; a sea fog's life in simulation) | the text but its last part | CC BY 4.0 |
| S13 | *Remote Sensing* 2021, 13, 1480 (a Yellow Sea fog in simulation) | the text | CC BY 4.0 |
