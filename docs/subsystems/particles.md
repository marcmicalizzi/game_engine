# particles

**Purpose.** Sparks and dust: small things thrown from a place that fly by drag, gravity and the wind until their lives end (roadmap R474, [04 §4.2](../plan/04-renderer.md)). An entity with a `world::Transform` and an `Emitter` throws them, and a document authors one as an `engine.particles.ParticleEmitter`. What each figure rests on, and which have no source at all, is [sparks and dust as measured](../experiments/particles-grounding.md).

**Status, 2026-12-24: the first stage, built and tested with no device; its three cases on a card have not run, and nothing is measured.** It ends at the simulated state. **Nothing draws a particle**: the forward pass their sprites need is R46's and does not exist, and [what the drawing stage needs](#what-the-drawing-stage-needs) says what else it will want. It is off by default (`particles.enabled`), and no host installs it.

## What it costs a world that has none

| World | What runs | What is held |
|---|---|---|
| built without it (`ENGINE_WITH_PARTICLES=OFF`, the minimal build, a build with no ECS) | nothing | nothing |
| the setting on, never an emitter | nothing: flecs leaves out a system whose query has matched no table | no pool |
| the setting on, the last emitter gone and its last particle dead | the system over the tables emitters stood in, now empty, once a tick; the pool is not walked | the pool |
| emitters, the setting off (the default) | the same system stepping over the emitters' tables without reading a row | no pool; the components are the entities' own |

`particles_tests.cpp` counts a tick's allocations with the setting off over a hundred emitters, and with it on after a hundred have been taken away before they threw, each against the same world without the system, and finds no pool in either. That flecs leaves the system out where there was never an emitter is read from its source, not held by a case. The first tick that has an emitter with the setting on makes the pool, which is then kept, because a footfall's puff is an emitter that comes and goes; turning the setting off gives it back. Particles outlive their emitter, so the pool is stepped until the last of them dies and then stands. An emitter that stays but throws nothing, one whose burst is long over, keeps it walked every tick: remove the component when it is done.

## The emitter

Behaviour is the record's and never the code's. The fields are in `schemas/particles.schema`: a rate or a burst, when it starts and how long it runs, the cone it throws into about the entity's +y, the leaving speed, size and life each as **a least, a mean and a most**, the particle's density, the air's own updraft, what its temperature does, and how fast a puff spreads. The record is written in degrees and millimetres and the component holds radians and metres.

**A figure nobody stated is refused, not guessed.** Zero in a size, a density, a speed's or a life's place means "not stated"; `check_emitter` turns such an emitter away with the field's name in the sentence, it throws nothing, and the ledger counts it. The defaults are all zero because no source gave a leaving speed for a spark, nor any figure for a footfall's puff. The page's measured figures (steel spheres of 10 to 70 µm at 1,400 °C, embers at 1,180 K) are what an author copies in, and what the cases fly.

`Thermal` says what a temperature does. `Cold` is the air's. `Burning` holds it for the particle's life, which is an ember. `Cooling` lets it fall toward the air's by an e-fold every `cooling` seconds, which is a speck that has gone out. No particle burns and then goes out: how long one burns has no source.

`start` is a time of the world's game clock, and an emitter throws from the first tick past it, so a game that makes one where a foot lands gives it the time it is and sees the burst on the next tick. A burst whose start has gone by, in a world loaded later, is not thrown.

## The ledger

`ParticleLedger` is the host's half and knows who flies without asking a particle: a life is a whole number of ticks drawn at birth. Each tick it frees the slots whose lives have ended, counts every emitter's births, makes room by the budget's rule, and names a slot, a state and a birth for each new particle, in ascending slots.

- **A birth is a function of the emitter's id and seed, the tick and its index among the tick's births**, and of nothing else: every draw is a counter hashed, and there is no generator whose state a different order could move. The number of births is the whole particles the rate completes in the tick, so over any time they are the rate's to within one.
- Emitters are taken by id, so neither the order the ECS gives them in nor a thread's shows. Two of one id throw nothing and are counted.
- A draw with least a, mean m and most b is a + (b − a) u^p, p = (b − m) / (m − a). The three numbers are what a source gives; the shape between them is a choice.
- **A tick that does not follow the last one empties the pool** (a load, a rewind). Particles are not saved. A steady emitter's pool is what it would have been again within its longest life.

### The budget

The pool is `particles.capacity` slots, 4,096 by default, and never grows. **When births want more slots than are free, the particle that has lived the largest share of its life goes first.** Between equal shares goes the one thrown later within its emitter's tick, then the one born earlier, then the larger emitter id. The order is total, so the same particles go on every machine. A birth has lived nothing, so none is refused while anything older flies, and a tick with more births than the pool has slots keeps the same number from every emitter. `LedgerStats` counts what was evicted in flight and what was refused at birth.

Everything a tick needs is made with the pool, 220 bytes a slot on the host: 80 of particle, 40 of who holds the slot and until when, and 100 of room for a tick in which every slot is born. So a burst past the whole pool allocates no more than a quiet tick, however many emitters it comes from. What grows is a list of the emitters themselves, to the most there have been.

The pool is one for the world, so a fire a long way off can cost a near one its last sparks. Choosing by distance needs an eye, and the simulation may not depend on one.

## The flight

`step_particle` (`kernel.h`) moves one particle by one tick and reads nothing but that particle and the tick's constants, so slots may be stepped in any order or in pieces. With w the velocity through the air and Re its Reynolds number, the air takes w up at β = (1 / τ)(1 + √Re / 9.06)² a second, τ = ρ_p D² / (18 μ), and

    w ← (w + Δt g) / (1 + Δt β),   v = u + w,   x ← x + Δt v

where u is the wind and the emitter's updraft, and g is gravity less the air's buoyancy.

- **It is stable at any step and never makes energy.** The loss in still air is at least (Δt g)² k / (1 + k) a step, k = 1 / (1 + Δt β), so a case asks that the energy fall on every tick with no slack.
- **It stops short.** One step a tick at 60 Hz takes a 30 µm steel spark leaving at 30 m/s 0.244 m where the closed form says 0.289 m; four steps 0.271 m, sixteen 0.283 m. `particles.substeps` is that choice, 1 by default. The terminal speed is exact whatever the step.
- **A puff spreads** by a random walk whose variance is diffusion's, 2 K t an axis. The walk is a hash of the particle's seed and its step.
- **The air** is still air at sea level, one density and viscosity, and one wind for the world (`set_wind`; a host has the scene's from `gfx::wind_at`). It has no gust, no eddy and no plume: an emitter's updraft is one speed for its particles' whole lives.
- **Nothing is hit.** A spark falls through the ground and a puff through a wall. A bounce needs the depth or the collision world, which is a later stage's.
- A position is a float from the corner of the 64 m cell the particle was born in, so a spark 10,000 km out flies as one at the origin does.

## On the card

`DeviceParticles` keeps the pool in two buffers, 32 bytes a slot that every tick rewrites and 48 that are written once, and records a tick as passes of the render graph: `particles.step`, then, when anything was born, `particles.upload` and `particles.place`. The ledger's births reach it inside the command buffer. **Nothing is read back**; the one function that reads is a test's.

`shaders/particle_step.slang` is `kernel.cpp` line for line. It uses only the operations a device must round correctly (add, subtract and multiply, and a reciprocal and a root built from them, as [the water's step](water_live.md) does), compiled so that none is fused or reordered, and drops speeds under 2⁻⁴⁰ m/s so that no value nears the floats a card may flush. The device case asks for the reference's bytes and not for a tolerance.

**That is asked of each card and promised for none.** Those rules fix the operations and their order; the direction a device rounds in is its own ([exact arithmetic in shaders](../experiments/exact-arithmetic-in-shaders.md)), and the water's step, built the same way, has given other bytes on a second card for a reason not yet found ([where the two cards part](water_live.md)). So a card on which the byte case is red while the module's own case is green, the one with no device that reads the SPIR-V for a fused or an undecorated operation, says something about the card first: compare the two states by how far apart they are before changing the step (the case prints the first slot that differs). The case is given no tolerance and is not left out for a card: it stays red, and is reported, until the operation that differs is named. What a declaration could still close is the rounding's direction (`RoundingModeRTE`), which needs the device to offer it and which no shader here declares. Nothing rests on two cards agreeing, because the ledger counts lives on the host and no gameplay reads a particle.

No host records it. Where it will go is the renderer's [frame steps](renderer.md#frame-steps), which exist for a simulation that owes ticks and may record a frame more than once.

## What the drawing stage needs

1. **R46's forward pass**, sorted, over the resolved linear picture. The [frame pass](renderer.md#frame-passes) point exists today and hands a pass the colour and the depth; what is missing is a pass that sorts sprites with the scene's other transparent things.
2. **Soft edges**: a sprite fades over a distance of its own size where it meets the surface the depth shows, or a puff at a foot is cut by the ground.
3. **Light on dust**: the sun with its shadow, the sky, and the lamps by the light grid ([lights by reach](renderer.md#lights-by-reach)). A puff's opacity is the mass of dust along the ray times an extinction, and the grounding page has no figure for that mass.
4. **A spark's own light**: a black body's at its temperature. `sky::blackbody_color` gives the colour at a luminance of one, and the radiance's fall with temperature is the fade, a factor of 360 in the red between 1,673 K and 1,180 K. A spark is narrower than a pixel at any distance, so it is drawn as the streak it leaves in the exposure with its light spread over that. It is also the small bright source a glare is for.
5. **What a traced reflection sees**: nothing. Sprites are in no acceleration structure, so a puddle beside a fire will show the flame's light and not its sparks. Whether that is worth a reflected copy is the drawing stage's to measure.
6. **Overlap near the eye**: a puff in the face is hundreds of layers over most of the picture. Its cost has not been measured and is the reason the stage must come with a bound on layers or a lower resolution.

**Dust as particles, and dust as a medium.** A puff is particles while it is a thing with an edge, near a foot or a wheel. Air that is dusty as far as one sees is [volumetrics'](volumetrics.md) haze. Nothing hands one to the other yet.

## LOD policy

Every tier's emitters throw, and the pool bounds them. An emitter whose record is not an entity throws nothing. Thinning by distance is the drawing stage's.

## Determinism

`derived`: no gameplay reads a particle, and none is hashed or saved. The state is still a function of the emitters, the wind and the tick alone, held by the cases that replay it and that step it under both executors.

## Invariants

- No slot past the capacity is named, and the ledger's count of who flies is the number of live particles in the field, every tick.
- A dead slot's bytes do not change.
- The same emitters give the same bytes, whatever order they come in.
- A tick allocates nothing for a particle: not a full pool's, and not the first burst past it.

## Public API

`include/systems/particles/`: `particles.h` (`ParticleSystem`, the tunables), `ledger.h` (`EmitterDesc`, `check_emitter`, `ParticleLedger`, the reference `ParticleField`), `kernel.h` (the state, the birth, the step) and `device_particles.h` (`DeviceParticles`).

**Depends on.** `base`, `containers`, `math`, `hash`, `log`, `ids`, `sim`, `ecs`, `schema`, `schemas`, `tunables`, `gfx`, `particles_schemas`.

## Capability contract (ADR-0027)

| Registration point | This capability | Status |
|---|---|---|
| Capabilities it requires | `engine_capability_requires(particles ecs)` | declared |
| Component and record types | `systems/particles/schemas/particles.schema`: `Emitter`, `ParticleEmitter` and its `materialize` declaration | written |
| Tick scheduler entry | `particles.tick`, phase `PostPhysics`, reads `Emitter` and `Transform`, writes the resource `particles.pool` | written |
| Render-graph passes | `DeviceParticles::record`, registered by no host | written |
| Content-build derived step | none | not needed |
| Protocol methods | none: its records reach the world through materialization | not needed |
| Tunables | `particles.enabled` (off), `particles.capacity`, `particles.substeps` | written |
| LOD policy | above | decided |
| Determinism | `particles::k_determinism` = `derived` | a case holds the replay |
| Zero cost when unused | above | cases hold it, but for what is said there to be read |
| Tests and size table | `tests/`, `tests/size_table.cpp` | green with no device; three cases need a card |
| Bench | `bench/particles_bench.cpp` | runs as the suite's smoke test; no time taken |
| Removal proof | `ENGINE_WITH_PARTICLES`, off in the minimal build and with the ECS | not built yet |

## Testing

`tools/dev.ps1 test -Filter particles`. With no device: `kernel_tests.cpp` (the range against the closed form as the step shrinks, terminal speeds, energy, cooling, a puff's spread, the fixed arithmetic, the SPIR-V's operations), `ledger_tests.cpp` (births, draws, refusals, the budget's rule, the pool's bounds, a replay) and `particles_tests.cpp` (the two worlds that hold nothing, the registration, the executors, a record). On a GPU, `device_particles_tests.cpp`: the card's pool against the reference to the byte. Benchmarks: `tools/dev.ps1 bench -Preset msvc-release -Filter 'particles.*'`.
