# Sparks and dust: what is measured, and what is not

- **Question ([04 §4.2](../plan/04-renderer.md)):** which figures a particle capability may stand on
  for a wood fire's sparks, a ground metal's sparks and a footfall's or an impact's puff of dust
  (roadmap R474), and which it has to leave to whoever authors the emitter.
- **Date:** 2026-12-23. **Machine state:** nothing was built, run or measured; a reading.
- **Decision:** none of its own. The capability's page, `docs/subsystems/particles.md`, says what it
  takes from here.

## How to read this page

A figure is **read** when the source's own text was read, and its terms are in
[the table of sources](#the-sources-and-their-terms). A figure is *derived* when it is arithmetic on
read figures, with the inputs beside it. A figure known only from a search result's extract is
marked **excerpt**: it is a pointer to something worth reading, and it sets no constant, no default
and no test's bound. What no source gave is listed under
[Figures with no source](#figures-with-no-source), and the code has a field with no default there.

Symbols: D the particle's diameter, ρ_p its density, ρ_a and μ the air's density and dynamic
viscosity, g gravity, v the particle's speed through the air, Re = ρ_a v D / μ, τ = ρ_p D² / (18 μ)
the time a slow particle takes to follow the air.

## The air and gravity

| Quantity | Value | Source |
|---|---|---|
| ρ_a, dry, near sea level | 1.205 kg/m³ | read, S7 (the page gives no temperature) |
| μ at 288.15 K | 1.733 × 10⁻⁵ Pa s | *derived* from S8: 3.62 × 10⁻⁷ lb s/ft² at 518.7 °R, times 47.880 Pa per lb/ft² |
| g | 9.80665 m/s² | read, S6, exact by definition |

## How a small sphere slows

Read, S3 (its Eq. 4): the drag coefficient of a smooth sphere is C_D = C₀ (1 + δ₀ / √Re)², with
C₀ δ₀² = 24 and δ₀ = 9.06, for Re up to 10⁴; at small Re it is Stokes' 24 / Re. So

    C_D Re = 24 (1 + √Re / 9.06)²

*Derived*: the acceleration toward the air's velocity u is β (u − v) with
β = (1 / τ) (1 + √Re / 9.06)². It is one expression over the whole range these particles cross, with
one square root and no power, which is why it was taken over the more common form with Re^0.687
(**excerpt** only, so not used).

*Derived*, from the same expression with no gravity and still air. With c = √(ρ_a D / μ) / 9.06 a
particle leaving at v₀ stops after

    x = (2 τ / c²) (ln(1 + c √v₀) + 1 / (1 + c √v₀) − 1)

and its terminal speed w solves w (1 + c √w)² = τ g (1 − ρ_a / ρ_p).

| Particle | D | τ | stops after, from 30 m/s | falls at |
|---|---|---|---|---|
| steel, ρ_p 7,874 | 10 µm | 2.52 ms | 0.0435 m | 0.024 m/s |
| steel | 30 µm | 22.7 ms | 0.289 m | 0.194 m/s |
| steel | 70 µm | 124 ms | 1.151 m | 0.815 m/s |
| wood, ρ_p 513 | 1 mm | 1.64 s | | 2.60 m/s |
| wood | 3.6 mm | 21.3 s | | 6.78 m/s |

The 30 m/s in the fourth column is a round figure for the arithmetic. It is not a spark's leaving
speed, which no source read here gives.

**What the drag table says about steps.** A 30 µm steel particle's τ is little more than one step at
60 Hz, and a 10 µm one's is a seventh of it, so an explicit step would be unstable. The implicit step
v ← (v + Δt (g + β u)) / (1 + Δt β) is stable for every Δt and never gains speed in still air.
*Derived* by stepping it: the 30 µm particle's stopping distance comes out at 0.847 of the closed
form with one step a tick, 0.938 with four and 0.982 with sixteen; the 70 µm one's 0.921, 0.977 and
0.994. The error is first order and always on the short side.

## Sparks from ground metal

Read, S1: bearing steel ground by a 170 mm wheel at 30 m/s of rim speed.

| Quantity | Figure |
|---|---|
| shape and size | spheres of 10 to 70 µm, mean about 30 µm |
| temperature at the contact | from 650 °C (a lower bound) to about 1,000 °C (an upper bound) |
| temperature in flight | the steel's melting point, about 1,400 °C, reached after leaving by oxidation within about 10⁻⁶ s |
| solidifying | over about 10 to 100 ms |
| rate of cooling | about 10⁵ °C/s |

So a spark is brightest just **after** it leaves, not at the wheel, and what heats it is its own
burning. The paper gives no leaving speed: its 30 m/s is the wheel's rim.

*Derived*: from 1,400 °C at 10⁵ °C/s toward 20 °C of air, an exponential fall starts with an e-fold of
1,380 / 10⁵ = 14 ms. It is an order of magnitude, since the rate is one, and it holds for a particle
that has stopped burning. A radiating sphere alone cools slower: 6 σ T⁴ / (ρ_p c_p D) at 1,673 K, black,
30 µm, with c_p 39.26 J/(mol K) (read, S5) over 55.845 g/mol, is 1.6 × 10⁴ K/s, so most of the rate
reported is the air's.

Density 7,874 kg/m³ is iron's (read, S7's companion table, the elements).

## Sparks from a wood fire

| Quantity | Figure | Source |
|---|---|---|
| glowing pine twigs, 6 to 8 mm thick and 40 mm long: the averaged maximum surface temperature | 1,180 ± 98 K | read, S2 |
| density taken for a firebrand of wood | 513 kg/m³ | read, S4: a model's default |
| density of a piece of candle bark | about 131.8 kg/m³ | read, S10 |
| base temperature taken for a firebrand | 900 K | read, S4: a model's choice |
| how long firebrands burn in light to moderate fuels | a few seconds to minutes; 15 s used | read, S9, citing earlier work |
| the gas's upward speed over whole burning trees of 2.4 to 4.1 kg, 1.8 m up, the 10 s peak | 1.4 to 7.3 m/s | read, S11, its Table 4 |
| the speed of the pieces that rose from them, 2.95 to 3.65 m up | 2.5 to 3.6 m/s | read, S11, its Table 4 |

The last two are the nearest measurement found to a fire's updraft and its sparks, and they are a
burning tree's, whose pieces are mostly leaves of more than 10 mm². They bound a bonfire's order of
magnitude and are **not** a campfire's; no default is taken from them.

A firebrand that glows is burning, so its temperature holds for its life rather than falling from the
moment it leaves: that is the difference in kind from a steel particle that has gone out, and the
reason the emitter's record says which of the two it is.

[campfire-flame](campfire-flame.md) holds the flame's own figures. The usual correlation for a
plume's centreline speed is an **excerpt** here and pins nothing, so the updraft an emitter's
particles ride is its author's to state.

## What colour a spark is

*Derived*, Planck's law with c₂ = 1.438776877 × 10⁻² m K (read, S6, exact), at the renderer's three
sample wavelengths (610, 550 and 465 nm), each against the same wavelength at 1,673.15 K:

| T | 610 nm | 550 nm | 465 nm | green over red | blue over red |
|---|---|---|---|---|---|
| 1,673 K | 1 | 1 | 1 | 0.361 | 0.0479 |
| 1,400 K | 6.4 × 10⁻² | 4.7 × 10⁻² | 2.7 × 10⁻² | 0.267 | 0.0203 |
| 1,180 K | 2.8 × 10⁻³ | 1.5 × 10⁻³ | 4.4 × 10⁻⁴ | 0.190 | 0.0076 |
| 1,000 K | 7.6 × 10⁻⁵ | 2.7 × 10⁻⁵ | 3.9 × 10⁻⁶ | 0.128 | 0.0025 |
| 900 K | 5.5 × 10⁻⁶ | 1.5 × 10⁻⁶ | 1.3 × 10⁻⁷ | 0.096 | 0.0011 |

A spark that cools from its melting point to 1,180 K loses a factor of 360 in the red, so its fade is
its temperature's and needs no curve of its own. What is not known is the emissivity of a burning
particle, so the radiance is a black body's and an upper bound.

## Dust

**No measurement of a footfall's or an impact's puff was read for this page**: not the sizes of what
is raised, nor its speed, spread, life or opacity. One thing follows from the drag table alone, with
a grain's density left open: even at steel's density a sphere of 10 µm takes up the air's motion in
2.5 ms and settles at 2.4 cm/s, and a lighter one is quicker to follow and slower to fall, so grains
that fine go where the air goes and not where their weight takes them.

One figure on what dust does to light was read, S12: over the sizes and compositions its authors
model, mineral dust's mass extinction efficiency runs from nearly zero to 1.2 m²/g, from the visible
to the thermal infrared together. No figure for the visible alone was read, so nothing takes it.

So the puff's record has a field for each of these and a default for none, and the stage that draws a
puff starts with the reading this page could not do.

## Figures with no source

| What | Where it would go |
|---|---|
| a ground spark's leaving speed and how long it is seen | the emitter's speeds and lives |
| a campfire spark's size, leaving speed and life | the emitter's sizes, speeds and lives |
| the updraft over a campfire or hearth | the emitter's updraft |
| a burning particle's emissivity | the drawing stage's radiance |
| how long a hot particle burns before it only cools | not modelled: an emitter's particles burn or cool |
| the sizes, speeds, life, spread and opacity of a footfall's or an impact's puff | the emitter's fields; the drawing stage's opacity |
| a dust grain's density | the emitter's density |
| how fast a puff's own turbulence spreads it | the emitter's diffusivity |

## The sources and their terms

Each was read as the text its page returned, not as a scan or a saved file.

| | What | How much was read | Terms, as its page states them |
|---|---|---|---|
| S1 | Dhami, Panda and Viswanathan, "Of fiery sparks & glittering spots", [arXiv 2204.00224](https://arxiv.org/abs/2204.00224), 2022 | the whole text | CC BY 4.0 |
| S2 | [Fire 5(2), 38](https://www.mdpi.com/2571-6255/5/2/38), 2022 | the whole text | CC BY 4.0 |
| S3 | Singh and others, [arXiv 2012.04813](https://arxiv.org/abs/2012.04813), 2020 | the whole text | CC BY 4.0 |
| S4 | Frediani and others, [Fire 8(10), 374](https://www.mdpi.com/2571-6255/8/10/374), 2025 | the whole text | CC BY 4.0 |
| S5 | NIST Chemistry WebBook, [iron, solid phase](https://webbook.nist.gov/cgi/cbook.cgi?ID=C7439896&Type=JANAFS&Table=on) | the table | standard reference data, copyrighted as a compilation; single values cited |
| S6 | NIST, CODATA 2022: [c₂](https://physics.nist.gov/cgi-bin/cuu/Value?c22ndrc), [σ](https://physics.nist.gov/cgi-bin/cuu/Value?sigma), [g](https://physics.nist.gov/cgi-bin/cuu/Value?gn) | the three pages | as S5 |
| S7 | NIST, densities of [compounds and mixtures](https://physics.nist.gov/PhysRefData/XrayMassCoef/tab2.html) and [elements](https://physics.nist.gov/PhysRefData/XrayMassCoef/tab1.html) | the entries used | as S5; "some density values are only nominal" |
| S8 | NASA Glenn, [air viscosity](https://www.grc.nasa.gov/www/k-12/airplane/viscosity.html) | the page | none stated on the page; a United States government page |
| S9 | Speer, Quaife and Sun, [arXiv 2608.07761](https://arxiv.org/abs/2608.07761), 2026 | sections 1 to 5 | CC0 |
| S10 | [a candle-bark firebrand's flight](https://www.mdpi.com/3042-5743/46/1/20) | the text | CC BY |
| S11 | [Frontiers in Mechanical Engineering, 651135](https://www.frontiersin.org/journals/mechanical-engineering/articles/10.3389/fmech.2021.651135/full), 2021 | its tables and their text | CC BY |
| S12 | [Atmospheric Chemistry and Physics 11, 1527](https://acp.copernicus.org/articles/11/1527/2011/), 2011 | the abstract | CC BY 3.0 |
