# bodies (systems)

**Status (2026-12-22, roadmap S25).** Written, not yet compiled or run: every statement below is what the code is written to do, and no figure on this page is measured.

**Purpose.** A materialized entity with a `world::Transform` and a `bodies::Body` gets a rigid body in a physics world its host made, and the body's place is the entity's transform. `engine.bodies.PhysicsProp` records materialize into the two components, so a document that says "a box of this size, moving" has a box that falls, lands and rests in a headless world, and where it rests is written back to the document ([sim](sim.md#write-back)). It does not make joints, characters, debris or the scene's ground: those are [physics](physics.md)' and [scene_collision](scene_collision.md)'s, and may live in the same `physics::World`.

**Why this shape.** Nothing a document authored could fall: `domain/physics` had bodies and no entities, the materialized world had entities and no bodies, and neither may know the other ([ADR-0028](../adr/0028-ecs-and-persistent-store.md) seam 5 keeps physics free of the ECS). This is the bridge, a capability of its own, and it follows the materialization hooks rather than a query over the ECS because the hooks carry the two things a query does not: the **order** entities are made in, which is what makes two runs the same bytes, and the **tier** changes, which are when a body comes and goes. The physics world is borrowed and not owned because a scene's ground, its debris and its characters have to be in the same world as its props for any of them to meet.

**Owned data.** One slot for each followed entity (`Slot`, 104 bytes: the transform the entity and its body last agreed on, the record's id, the body's handle, what it was made from, its tier and flags), the map from record id to slot, and the table of shapes shared by exact parameters, each let go when its last user goes. It owns the bodies and shapes it made and removes them when it is destroyed. Entities are kept by `Id128`, never by a flecs id across ticks. A body's `user_data` is its slot's index, which is how `entity_of(BodyId)` names the entity in a contact or a ray's hit; it checks that the slot holds that very body, so a body another owner made in the same world is nobody's entity whatever number it carries.

**Installing it.** `install(SimWorld&, SimScheduler&, physics::World&)` once, outside a tick; then `scheduler.add_hooks(system.hooks())` **after** the entity store's hooks, since this one finds the entity the first one made and returns no handle. The three things it is given outlive it. **From then on this system steps the physics world**, once a tick and by the entity world's own step (`SimWorld::step_seconds`), so its host must not: if both do, the world runs two steps a tick, at twice its speed, and the second step drops the first one's contact events.

## The tick

| System | Phase | What it does |
|---|---|---|
| `bodies.push` | `Physics` | wakes the sleepers round whatever went or was moved, then sends each kinematic body to its entity's transform |
| `bodies.step` | `Physics` | steps the physics world once |
| `bodies.read_back` | `PostPhysics` | copies each active dynamic body's transform to its entity, and marks the component modified so that write-back sees it |

The first two write one scheduler resource (`bodies.world`), which keeps them in that order; a system that adds bodies or impulses to the same world in those phases names the same resource.

**All three run at every tier**, though a body is made at two: the physics world holds the scene's ground, debris and characters too, and they are stepped whichever tiers a host's `set_active_tiers` names. What was stepped is read back, or a body that moved and fell asleep unread would leave its entity behind. A mask of no tier at all runs no system of the scheduler's, these included, and `occupied_tiers` of an empty population is that mask: a host with a physics world and no entities yet does not hand it over.

- **A dynamic body owns its entity's transform.** What another system writes there is overwritten while the body is awake, and not noticed while it sleeps. To move a dynamic prop, edit its record or push it.
- **A kinematic body follows its entity's transform**, whoever moves it (a [`kinematics`](kinematics.md) velocity, a script). It is given the velocity that takes it there within the step, which is what lets it push. When the transform stops changing the body is put exactly on it with no velocity: a second move to the same place would leave the first one's rounding as a speed, and the body would creep.
- **A static body does not follow its transform.** It moves only when its record is edited.
- **A resting body is not read back**: a sleeping body is read once after it stops and then not again until something wakes it, so its transform is not written, its component is not marked and no write-back row is made. With every body asleep the read-back is one comparison. **What is still paid every tick** is the push's walk of the slots, one a followed entity of any motion, and for each kinematic body, moved or not, a lookup of its entity and a read of its transform. While any body in the world is awake it asks each of its dynamic bodies whether it is active, since the physics module has no list of the active ones; the transform is read only for those that are.

## An edited record

The driver hands an edited record to the hooks after the entity store has rewritten its components.

| What changed | What happens to the body |
|---|---|
| nothing the two components hold (its name) | nothing: it keeps its place and its speed |
| its position or orientation | it is moved there at once, at rest |
| its shape, size, mass, friction, restitution or motion | it is removed and made again at the entity's transform, at rest |

The entity store rewrites every mapped field, so an edit of any kind also puts the record's position into the transform. With write-back at every tick the two are the same. **With a slower write-back an edit of a moving prop puts it back where its record last said it was**, at rest: the record is the authority and the edit is newer than what the world had not yet said.

**What rested on a thing falls when the thing goes.** The backend leaves a sleeping body asleep when what is under it is removed or put elsewhere, so a crate would hang where its table was. Each body that is removed or moved by its record leaves a note of its place, and the next tick wakes this module's own sleeping dynamic bodies whose bounding spheres reach it with 5 cm to spare; a sleeper another owner made in the same world (debris) is that owner's to wake. Spheres are loose round a long thin box, so some bodies are woken that need not be; they fall asleep again.

## Tiers

**A body at LOD0 and LOD1, none past it** ([05 §5.11](../plan/05-simulation.md#511-integration-notes)). The system follows an entity at every tier and makes or removes its body as the tier hooks say:

- demoted past tier 1: the transform is stored on the entity, and the body is removed;
- promoted back: a body is made at the entity's transform, at rest;
- between tiers 0 and 1: nothing.

It never picks a tier. The tier an entity is materialized at counts once, when it is first seen: the driver passes its own configured tier on every edit, and an entity that has been promoted since keeps the tier it was given.

**A support demoted alone drops its load.** Its body goes as a deleted one's does, so a crate at tier 1 on a table that went to tier 2 wakes and falls, to the ground or, with no body under it, for good, and write-back follows it into the document. This is what happens today and not a decision that it should: whoever assigns tiers moves a support and what rests on it together until it is settled.

**Coming back wakes a body, and can write it.** A promoted dynamic body starts awake whatever it was doing when it left, so it is read back every tick for at least the half second the backend takes to put it to sleep, and each change of its transform, a hair's included, is written to the document. A tile of props crossing the edge of tier 1 can write every one of them.

### What a body loses

**Its velocity**, when it is demoted and when the world is saved. A crate that is falling when every observer leaves hangs where it was until one comes back, and falls from there, at rest. Neither the component nor the record has a field for it, so a run saved while something moves and loaded again is not the run left unbroken ([05 §5.10](../plan/05-simulation.md#510-determinism-and-replay)). A stack put to sleep, demoted and promoted comes back awake and settles again, within the backend's 2 cm of allowed penetration.

## Refusals

A body that cannot be made is not made: the entity still exists with its components, `stats().refused` counts it for as long as it should have a body and has none, and each reason is logged once.

| `Refusal` | When |
|---|---|
| `Size` | a size the shape reads is zero, negative or not finite, or outside 0.1 mm to 1,000 km |
| `Mass` | negative or not finite, or neither 0 nor between a milligram and 10^15 kg |
| `Surface` | a negative friction, or a restitution outside 0 to 1 |
| `Pose` | a position outside the world, or an orientation of no length (one of another length is normalized) |
| `Full` | the physics world is at its `max_bodies` |
| `Backend` | the physics world refused for a reason it logged |

**The ranges are a choice, with a margin, and not the backend's limits**: wider than any prop, and inside where its float32 inertia overflows. A cube of half extent h at 1,000 kg a cubic metre has an inertia of 16/3 · 1,000 · h⁵, which passes 3.4·10³⁸ near h = 9,000 km, nine times the largest size allowed. The mass range is held against an authored mass alone, not one taken from the volume. A record without a `half_extent` is a box of no size and is refused: the schema language has no default for a `vec3`. A refused entity is tried again when an edit changes its body or its place, or its tier changes, not when room is made. **A mass of 0 is taken from the shape's volume** at the backend's density of 1,000 kg a cubic metre, water's.

**Determinism: hashed.** The backend is bit-identical at any worker count when it is given the same bodies in the same order ([physics](physics.md#determinism)), so the order is the whole of what this module has to keep: bodies are made in the order the hooks are called, which the driver makes parents first and then by record id, and every loop walks the slots by index. Neither hash map is ever walked. Slots are reused last freed first, so the order after deletions is a function of the run's own history.

**Invariants.**
- `Body`'s defaults are `physics::BodyDesc`'s, and `PhysicsProp`'s are `Body`'s.
- A static record is never written back.
- A resting body is neither read back nor written back.
- The same records end on the same bytes at one worker and at four, and in whatever order they were inserted into the document.
- A body never outlives its entity or its `Body` component, whatever removed them, nor the system.
- After the last record is deleted the physics world holds none of this module's bodies or shapes.

**Public API.** `include/systems/bodies/bodies.h`: `BodySystem` (`install`, `hooks`, `stats`, `entity_of`, `body_of`), `BodyStats`, `Refusal`, `check_body`, `k_determinism`, `k_body_tiers` and the size and mass ranges. Types from `schemas/bodies.schema`: `Body` (component), `PhysicsProp` (record) and its mapping, `BodyShape`, `BodyMotion`.

**Depends on.** `base`, `containers`, `math`, `log`, `ids`, `sim`, `ecs`, `physics`, `schema`, `schemas`, `bodies_schemas`.

**Testing.** `tools/dev.ps1 test -Filter bodies`; no case opens a device. Each invariant above has a case, and so have a box dropped on another and its record's position, a kinematic entity pushing a box, a demotion and a promotion, an edit of the shape, of the name and of the place, the refusals, a contact naming its two entities, a crate falling when its table is deleted or is demoted alone, and the step under a narrowed tier mask. Benchmarks: `tools/dev.ps1 bench -Preset msvc-release -Filter 'bodies.*'`.

**Performance notes.** `bodies.tick_resting`, `bodies.tick_one_awake` and `bodies.tick_falling` tick the whole scheduler over 100, 1,000 and 10,000 boxes: all asleep, all but one asleep, all awake; not measured yet. Waking is the product of the bodies that went and the sleepers left, so removing a thousand from among a thousand is a million distance checks, once.

**Not yet.** No host installs it (roadmap S144): engine-host's `session.materialize` answers `unknown type` for a `PhysicsProp` until it does. The velocity a body had; a wake that asks the backend's broad phase instead of measuring; a list of active bodies from the physics module, for a world where a few of many are awake.

## Capability contract (ADR-0027)

This is a capability: it was added without editing `core/`, `foundation/`, the render graph, the scheduler, or another capability, and it can be removed from the build the same way.

| Registration point | This capability | Status |
|---|---|---|
| Capabilities it requires | `engine_capability_requires(bodies ecs physics)` | declared; off when either is off |
| Component and record types | `systems/bodies/schemas/bodies.schema`: `Body`, `PhysicsProp` and its `materialize` declaration | written |
| Tick scheduler entry | `bodies.push`, `bodies.step`, `bodies.read_back`, in the scheduler's table | written |
| Render-graph passes | none: whoever draws reads the transforms | not needed |
| Content-build derived step | none | not needed |
| Protocol methods | none: its records reach the world through materialization | not needed |
| Tunables | none: what a body is like is its component's | not needed |
| LOD policy | tiers 0 and 1 (above) | decided |
| Determinism | `bodies::k_determinism` = `hashed` | cases written |
| Zero cost when unused | no linked code (`ENGINE_WITH_BODIES=OFF`); installed with no `Body`, no slot and the backend's step of an empty world | written |
| Tests and size table | `tests/bodies_tests.cpp`, `tests/size_table.cpp` (`Body` 36, a slot 104) | written |
| Bench | `bench/bodies_bench.cpp` | written |
| Removal proof | `ENGINE_WITH_BODIES`, off in the minimal build and without the ECS or physics | not built yet |

**Removing it.** `cmake --preset msvc-minimal` (or `-DENGINE_WITH_BODIES=OFF`, or `msvc-no-ecs`) drops the module, its tests, its bench and its schema library; the module disappears from `build/<preset>/modules.json` and is listed there under `disabled_capabilities`. Everything else still builds and passes.
