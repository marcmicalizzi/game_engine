# deformation (systems)

**Status (2026-12-22, roadmap S68, stage 1).** Written, not yet compiled or run: every statement below is what the code is written to do, and no figure of this module's is measured. The figures quoted are the solver's, each with its page.

**Purpose.** A materialized entity with a `world::Transform` and a `deformation::DeformableVolume` gets a **cage** in a physics world its host made: a coarse soft body, copied from a volume the host gave this system under an id. The cages of that world are held against the two budgets of [ADR-0029](../adr/0029-deformable-volume-budgets.md), tick by tick, and going over one is counted and logged. It is the abstraction [ADR-0026](../adr/0026-deformable-volumes-first-class.md) asks for over the solver there is, and the thing the later stages hang on. It draws nothing, holds a cage to nothing, and does not say where one has got to.

**Why this shape.** `domain/physics` has had soft bodies, their budget and their strain limit since E19 and ADR-0029, and nothing in the materialized world could have one. The solver is general and knows no entity; which volumes exist, which of them is the hero and which are near enough to be worth a cage are the simulation's to say, so they are a capability above it, like [bodies](bodies.md). It follows the materialization hooks for the reason `bodies` does: they carry the order things are made in and the changes of tier, and a query over the ECS carries neither.

**Owned data.** One slot for each followed entity (`Slot`, 96 bytes: where its cage was placed, its id, the component the cage was made from, the cage's handle, its tier and flags), the map from entity id to slot, and one copy of each volume it was given, which stays for the system's life. It owns the cages it made and removes them when it is destroyed. Entities are kept by `Id128`, never by a flecs id across ticks.

**It does not step the physics world.** A cage is an object of the `physics::World`, and `World::step` is the only thing that advances one: the solve, the strain clamp and the measuring of both are inside it. In a scheduled world that step is [`bodies.step`](bodies.md#the-tick)'s, so the cages move with the rigid bodies they touch and are solved in one phase of one step. A step taken here as well would run everything in the world twice a tick. That is also why the capability requires `bodies`, though its library links none of it: without a stepper its cages would never move.

**Installing it.** `install(SimWorld&, SimScheduler&, physics::World&)` once, outside a tick, on the world a `BodySystem` steps; then `scheduler.add_hooks(system.hooks())` **after** the entity store's hooks. The order of the two capabilities' installs does not matter. The three things it is given outlive it. Then `add_volume(id, description)` for each volume, before the entities that name it.

## The tick

| System | Phase | What it does |
|---|---|---|
| `deformation.report` | `PostPhysics` | reads what the step's cages cost and counts it against the two budgets |

It reads the scheduler resource `bodies.world`, runs at every tier (the world is stepped at every tier) and is `Derived`: its figures are wall clock, they are in no hash, and nothing is decided from them. Making and removing cages is not in the tick; it happens in the hooks, outside one.

**With no cage in the world** the tick is one call that asks the physics world how many soft bodies it has and clears the last figures. No slot, no log line, no count.

## The two budgets

`report()` answers with a `BudgetReport`:

| Field | What it is |
|---|---|
| `last` | the last step's `physics::SoftBodyBudget`: milliseconds and overrun for the ambient volumes and for the hero, the number of heroes, the strain clamp's sweeps |
| `ticks` | the ticks that had a cage in the world, awake or asleep |
| `ambient_over`, `hero_over` | of those, the ticks past 1.5 ms and past 2.5 ms |
| `heroes_over` | the ticks with more than the one hero the allowance is for |
| `worst_ambient_ms`, `worst_hero_ms` | the dearest tick of each |

A cheap tick after a dear one takes nothing back. The first tick over either budget is logged with its four figures; the rest are only counted, since a scene over budget is over it sixty times a second.

- **The figures are of the physics world, not of this system**: a soft body another owner made there is in them, and the budgets are for all of them.
- **There is no figure for one cage.** The step measures the phase, and splits it between ambient and hero by particles times iterations of the cages that are awake.
- **Nothing is demoted for its cost.** ADR-0029 demotes ambient volumes farthest first when they are over; that needs the tiers of roadmap S71 to demote them to. Here an overrun is said and not acted on.
- **A debug build is over budget with a few small cages.** The budgets are of a release build.

A cage's size is held to ADR-0029's too. More than 800 particles is refused when the volume is given. An ambient cage of more than 256, one solve group of the backend, is made, and counted in `stats().wide`: it costs more on several workers and does not solve faster.

## A volume and an entity

`add_volume` copies the arrays of a `physics::SoftBodyDesc`; its `transform` and `hero` are not read, because they are each entity's. Any number of entities name one volume and each has a cage of its own. What the material's numbers mean (edge compliance, the volume compliance and the cell size it is converted by, the strain limit) is the solver's page's: [soft bodies](physics.md#soft-bodies-and-how-they-map-onto-adr-0026). A volume is given in code until the content build makes them ([07 §7.10](../plan/07-content-pipeline.md#710-deformable-volume-assets)).

| `DeformableVolume` | What it says |
|---|---|
| `volume` | the id of the volume the cage is a copy of |
| `role` | `Ambient` or `Hero`: the budget it is counted against |
| `gameplay` | whether gameplay reads its particles |

**`gameplay` changes nothing about the cage yet.** ADR-0026 keeps a volume gameplay reads on the CPU and in the simulation's hash, and lets one that only has to look right go elsewhere. There is one solver today and it is on the CPU, and a cage of either kind pushes the rigid bodies it touches, which are hashed. So every cage is solved the same way, and the flag is carried and counted (`stats().gameplay`). A cage's particles are in no component, so the [tick hash](ecs.md) does not cover them: a difference in one shows there only through what it pushes.

**An entity's transform is where its cage was placed, not where it has got to.** A cushion that falls off a shelf leaves its entity on the shelf. Its particles are read through `cage_of(entity)` and the physics world. Moving the entity with its cage is the next stage's, with drawing, which needs the same answer.

| What an edit changed | What happens to the cage |
|---|---|
| nothing the two components hold | nothing: it keeps its shape and its speed |
| `gameplay` | nothing but the count |
| `volume`, `role`, or the entity's transform | it is removed and made again at rest at the entity's transform |

The physics world has no way to move a soft body or to change which budget it is on, so a new one is the only way to say either.

**A cage meets rigid bodies and not other cages.** The backend has no contact between one soft body and another ([ADR-0026](../adr/0026-deformable-volumes-first-class.md) leaves it for later), so two cushions pass through each other.

**One entity is a rigid body or a deformable volume, not both.** Nothing refuses the pair: it gets a body and a cage in the same place, which push each other apart. The cage of something with a rigid part inside it is roadmap S69's.

## Tiers

**A cage at tier 0, none past it.** ADR-0026's table has five tiers and only the first has anything to show for itself yet: a reduced cage at about a quarter of the cost (T1) needs a second cage and a blend between the two (roadmap S71), and holding the full one at tier 1 in its place would spend the ambient budget at four times the table's price. The system follows an entity at every tier and makes or removes its cage as the tier hooks say:

- demoted past tier 0: the cage is removed;
- promoted to tier 0: the cage is made at the entity's transform, **in its rest shape and awake**, as one materialized there is;
- between the tiers past 0: nothing.

**What a cage loses when it goes** is its shape, its speed, how far it had moved and whether it was asleep: the entity has nowhere to keep them. A cushion that had fallen is back where it was placed and falls again. A hero is demoted by distance like any other; what ADR-0029 protects it from is being demoted for its cost.

**A cage that goes wakes nothing.** For a change of tier that is what `bodies` does too: it is not an event in the world. For a deletion it is a fault: a crate asleep on a cushion hangs where the cushion was, because the backend leaves it asleep and `bodies` wakes sleepers only round bodies of its own. It stands until `bodies` can be told of a place that was disturbed.

**A rigid body outlives the cage under it.** `bodies` keeps a body to tier 1 and this module a cage to tier 0, so a crate on a cushion, both at tier 1, has nothing under it: asleep it stays, awake it falls. The two change tier together only when the assigner is told to move them together (roadmap S146).

## Refusals

A volume that cannot be one is not taken, and `add_volume` says why. A cage that cannot be made is not made: the entity still exists with its components, and `stats().refused` counts it for as long as it is at tier 0 without one. Each reason is logged once.

| `Refusal` | Of | When |
|---|---|---|
| `Taken` | a volume | the null id, or one that names a volume already |
| `Size` | a volume | fewer than two particles, or more than 800 |
| `Attached` | a volume | it has attachments (roadmap S69) |
| `Unknown` | an entity | it names a volume nobody added |
| `Pose` | an entity | a position outside the world, or an orientation of no length (one of another length is normalized) |
| `Full` | an entity | the physics world is at its `max_bodies`, which rigid and soft bodies share |
| `Backend` | an entity | the physics world refused the volume: an index out of range, no iterations, a strain limit that is none |

A refused entity is tried again when the driver hands it over again or it is promoted, not when a volume is added or room is made.

**Determinism: hashed**, for every cage, whatever `gameplay` says, for the reason above. The backend is bit-identical at any worker count when it is given the same bodies in the same order ([physics](physics.md#determinism)), so cages are made in the order the hooks are called and neither hash map is ever walked.

**Invariants.**
- A cage made from an entity moves as one made by hand from the same volume at the same place, to the bit.
- The physics world is never stepped here.
- A tick over a budget is counted, and no later tick takes it back.
- A cage never outlives its entity or its `DeformableVolume` component, whatever removed them, nor the system.
- After the last entity goes the physics world holds none of this module's soft bodies, and from the next tick the report's last figures are zero.
- A steady tick makes no allocation of the engine's.
- The same entities end on the same bytes at one worker and at four.

**Public API.** `include/systems/deformation/deformation.h`: `DeformationSystem` (`install`, `hooks`, `add_volume`, `stats`, `report`, `cage_of`), `VolumeStats`, `BudgetReport`, `count_step`, `Refusal`, `k_determinism`, `k_cage_tiers`. Types from `schemas/deformation.schema`: `DeformableVolume` (component), `VolumeRole`.

**Depends on.** `base`, `containers`, `math`, `log`, `ids`, `sim`, `ecs`, `physics`, `schema`, `schemas`, `deformation_schemas`; and, for its cages to move, `bodies` in the same world.

**Testing.** `tools/dev.ps1 test -Filter deformation`; no case opens a device. Each invariant above has a case but the second, which is held by the first: a second step a tick would leave the two cages apart. The budgets are held with figures handed to `count_step` and, in a ticking world, to whatever the physics world measured, never to a time. The allocation case counts the engine's allocators; the physics backend has a heap of its own that they do not see. Benchmarks: `tools/dev.ps1 bench -Preset msvc-release -Filter 'deformation.*'`.

**Performance notes.** Not measured yet: `deformation.tick_eight` (a tick with eight default cages, 216 particles each, at one worker and at eight), `deformation.bare_eight` (the same eight in a bare physics world) and `deformation.tick_one` (one cage, at one worker and at eight).

**One cage is slower on eight workers than on one**, by the figures there are: 0.80 ms against 1.37 ms for the 216-particle default at its two sub-steps ([E19](../experiments/e19-lattice-cage.md)). A cage of up to 256 particles is one group of the backend's solve, so the other workers find nothing to do and spend time looking ([physics](physics.md#how-wide-one-cages-solve-can-go-and-why-it-is-not-the-worker-count)). Width pays across cages and not within one: eight cages of 512 went from 7.5 ms on one worker to 1.2 ms on eight. A scene with one volume in it is therefore not helped by a wider pool.

**A scheduled step is one sub-step.** ADR-0029's default cage takes two, and E19 found them to be what keeps a large one from taking a permanent set. `bodies.step` takes one, for the whole world, so a cage here is solved half as often as the default is meant to be, for less time and with less stability, until the step's owner can be asked for two.

**Not yet.** A record type, so that a document can hold a volume (nothing materializes one from a document today); a host that installs it; the entity following its cage; drawing, through the deformed-vertex pool; attachments to a bone or a body and layers (S69); the reduced tiers, the blend between them and demotion for cost (S71); damage (S72); a hash of the particles of volumes gameplay reads, and another path for those it does not.

## Capability contract (ADR-0027)

This is a capability: it was added without editing `core/`, `foundation/`, the render graph, the scheduler, or another capability, and it can be removed from the build the same way.

| Registration point | This capability | Status |
|---|---|---|
| Capabilities it requires | `engine_capability_requires(deformation ecs physics bodies)` | declared; off when any is off |
| Component types | `systems/deformation/schemas/deformation.schema`: `DeformableVolume` | written |
| Tick scheduler entry | `deformation.report`, in the scheduler's table | written |
| Render-graph passes | none: nothing is drawn yet | a later stage |
| Content-build derived step | none: a volume is given in code | a later stage |
| Protocol methods | none | not needed |
| Tunables | none: the budgets are ADR-0029's constants | not needed |
| LOD policy | tier 0 (above) | decided |
| Determinism | `deformation::k_determinism` = `hashed` | cases written |
| Zero cost when unused | no linked code (`ENGINE_WITH_DEFORMATION=OFF`); installed with no `DeformableVolume`, no slot and one call a tick | written |
| Tests and size table | `tests/deformation_tests.cpp`, `tests/size_table.cpp` (`DeformableVolume` 24, a slot 96) | written |
| Bench | `bench/deformation_bench.cpp` | written |
| Removal proof | `ENGINE_WITH_DEFORMATION`, off in the minimal build and without the ECS, physics or `bodies` | not built yet |

**Removing it.** `cmake --preset msvc-minimal` (or `-DENGINE_WITH_DEFORMATION=OFF`, or `msvc-no-ecs`) drops the module, its tests, its bench and its schema library; the module disappears from `build/<preset>/modules.json` and is listed there under `disabled_capabilities`. Everything else still builds and passes.
