# physics (domain)

**Purpose.** The simulated world: rigid bodies, collision shapes, queries, contact events, a
debris pool, and XPBD soft bodies, on a fixed step ([05 §5.11](../plan/05-simulation.md#511-integration-notes),
[§5.13](../plan/05-simulation.md#513-deformable-surfaces-and-soft-bodies),
[ADR-0026](../adr/0026-deformable-volumes-first-class.md)). [Jolt Physics](https://github.com/jrouwe/JoltPhysics)
5.6 (MIT) is the backend and does not appear in the public surface. An optional capability
([ADR-0027](../adr/0027-additive-capabilities.md)): `ENGINE_WITH_PHYSICS=OFF`, or a `*-minimal`
preset, leaves the module, its tests, its bench, and the Jolt download out of the configuration
entirely.

**Owned data.** The `physics::World` owns everything: the backend's body table, the shape table
(shapes are immutable and shared by handle), the constraint table, the soft-body table with its
attachments, the debris ring, and the contact buffer of the last step. Nothing else may hold a backend object.
Transforms read out of a `World` are copies; the world is the source of truth between steps and
the only thing that advances it is `step()`.

**Invariants.**
- No public header names a `JPH` type, includes a Jolt header, or is affected by Jolt's build
  flags. The backend lives behind `World::Impl` in `src/`.
- A handle is `SlotMap`-shaped: a stale or null `BodyId`, `ShapeId`, `SoftBodyId` or
  `ConstraintId` fails every lookup rather than aliasing a live object.
- No constraint outlives a body it holds: destroying a body destroys its constraints first, in the
  order of their handles.
- A constraint past `WorldOptions::max_constraints` is refused with `LimitReached` and counted in
  `WorldStats::constraints_refused`; those already made are untouched, and none is dropped in
  silence.
- A sensor pushes nothing and is pushed by nothing; every contact event it is in says so
  (`ContactEvent::sensor`).
- `layers_collide` is symmetric, and `Layer::Query` collides with nothing.
- A shape that bodies still reference cannot be destroyed (`destroy_shape` returns false).
- The step is fixed and reads no wall clock. `tick()` counts steps and nothing else.
- Contact events are drained by the caller after `step()`; no caller code ever runs on a
  backend worker thread.
- The contact buffer carries at most one event per (body pair, phase) per step, ordered
  deterministically, with `a < b`.
- Spawning past `debris_cap` destroys the oldest piece rather than growing the pool.
- A `step()` that has returned has left nothing of its own in the job system's queues
  (`WorldStats::backend_jobs_pending` is 0), so the number of live backend jobs is bounded by
  one step and never by how fast the pool drains.
- Two worlds built by the same sequence of calls and stepped the same number of times produce
  bit-identical transforms, whatever worker count each was given.
- A cage with a `max_strain` holds no edge outside that limit once `step()` has returned, to
  within one part in a thousand of the edge's rest length, unless both its ends are pinned or the
  clamp ran out of sweeps (`SoftBodyBudget::strain_clamp_saturated`). A cage with no limit runs no
  clamp and keeps no extra state.
- A cage with a `max_velocity` has no particle faster than it once `step()` has returned
  (`read_soft_body_velocities`), whether or not the strain clamp moved it after the backend
  ("The velocity limit", below).
- `WorldStats::soft_body_budget` describes the step that has just returned and nothing else: it is
  per step, unsmoothed, and wall clock rather than a sum of per-worker time
  ([ADR-0029](../adr/0029-deformable-volume-budgets.md)).

**Public API.** Points in the world are `WorldPos` and everything else is `Vec3`
([Far from the origin](#far-from-the-origin)). `domain/physics/types.h`: `BodyTransform` (a
`WorldPos` and a rotation: where a body is), `Status`/`status_name`, `Layer`/`layer_name`/
`layers_collide`/`LayerMask`, `MotionType`, and the four handle types.
`domain/physics/constraints.h` ([Constraints](#constraints)): `ConstraintEnds`, `MotorMode`,
`MotorDesc`, and the four descriptions, `FixedConstraintDesc`, `DistanceConstraintDesc`,
`HingeConstraintDesc` and `SliderConstraintDesc`.
`domain/physics/soft_body.h`: `SoftEdge`, `SoftVolumeConstraint`, `AttachmentKind`,
`SoftAttachment`, `SoftBodyDesc`, `k_soft_body_constraint_batch` and `soft_body_solve_width`,
and the two cage builders `build_cloth_sheet` and `build_lattice_volume` with
their `ClothSheet` and `LatticeVolume` results.
`domain/physics/deformable.h` ([ADR-0029](../adr/0029-deformable-volume-budgets.md)): the budget
constants `k_deformable_ambient_budget_ms` / `k_deformable_hero_budget_ms`, the cage sizing
constants and `cage_size_verdict`, `volume_compliance_for`, `edge_compliance_for`, `lattice_edge_compliance_for` with `LatticeEdgeCompliance` and `edge_shear_share` (C51), and `SoftBodyBudget`. `domain/physics/physics.h`: `WorldOptions`,
`WorldStats`, `temp_allocator_size_for`, `CompoundChild`, `HeightfieldDesc`, `BodyDesc`,
`RayHit`, `ShapeHit`, `OverlapHit`, `ContactPhase`, `ContactEvent`, and `World` itself — shape creation
(box, sphere, capsule, convex hull, triangle mesh, heightfield, compound), what the backend holds
for a shape (`shape_memory`: bytes and triangles, its own or with its children), shapes built on
a worker and adopted on the world's thread (`BuiltShape`, `BuiltChild`, `build_mesh`,
`build_compound`, `built_memory`, `built_shape_count`, `adopt_shape`; [below](#shapes-built-on-a-worker)), body creation and
destruction, transform and velocity access, `move_kinematic`, activation and sleep, the batch
`read_transforms`, constraints (`create_constraint`, `destroy_constraint`,
`set_constraint_enabled`, `set_motor`, `hinge_angle`, `slider_offset`), `spawn_debris`, soft-body
creation and `read_soft_body_vertices` (relative to an origin the caller names), `cast_ray`,
`cast_shape`, `cast_sphere`, `overlap_shape`, `overlap_sphere`, `step`, `contact_events`, and
`stats`. `domain/physics/character.h`
([The character](#the-character)): `Ground`/`ground_name`, `CharacterConfig`, `CharacterInput`,
`CharacterState`, `hash_character_state`, and `CharacterBody` — `create`, `step`, `teleport`,
`state`, `feet`, `eye`, `hash`. `domain/physics/buoyancy.h` ([Floating](#floating)): `WaterPiece`,
`BuoyancySettings`.

**Depends on.** `base`, `containers`, `math`, `hash` (the character's state chain), `time`,
`jobs`, `log`.

---

## Shapes built on a worker

**A mesh or a compound shape can be built off the world's thread, and put into its table on it**
(2026-10-24, roadmap W71). The world's calls are the stepping thread's: its shape and body tables
are plain slot maps, and a body is made from a shape by looking it up there. But a shape is
immutable once built, and building one — for a triangle mesh, the backend's bounding-volume tree
over its triangles; for a static compound, the tree over its children — touches nothing of the
world's. So `World::build_mesh` and `build_compound` (`const`, and **thread-safe**: any thread, any
number at once, beside every call of the world's own thread) return a `BuiltShape`: a move-only
handle holding the backend's own reference, in no table. `World::adopt_shape`, on the world's
thread, puts it into the table as `create_*` would have — a slot and a reference — and the built
handle may be released at once. A compound is built over built children (`BuiltChild`) and takes
its own references to them, so a child cached by its builder serves every compound placed from
it, adopted or not.

Its first user is the walker's collision, which builds a tile's proxies and compound ahead of its
ring on a worker and makes the bodies on its tick ([scene_collision](scene_collision.md#the-placements-built-ahead)).
**Nothing about a built shape depends on the thread**: `create_mesh` and `create_compound` are now
the same builds followed by the same adoption, so a shape built on a worker is the one the world
would have built. `physics: shapes built on workers collide as the world's own` holds it: four
threads build a mesh and a compound of two of it while the world's thread makes bodies of its own,
and a ray meets each adopted compound at the fraction it meets the world's own, to the bit.

**The count of them is the leak check.** `built_shape_count` is how many built shapes are alive
(made and not yet released), whichever thread holds them: a caller that builds on workers checks
its counts by it and by `shape_count`. Every built shape must be released before its world shuts
down — a release after would reach freed memory — and `shutdown` asserts that none is alive.

## Which piece a cast hit

**`RayHit::child` and `ShapeHit::child`** (roadmap A43): the child of the hit body's compound the cast met, as its index in the order `create_compound` or `build_compound` was given the children — Jolt's static compound keeps its sub-shapes in that order, and the sub-shape id of the hit decodes to it (`CompoundShape::GetSubShapeIndexFromID`). 0 for a body whose shape has no children, which is also the answer for a compound of one, since that is built as the child placed. **Why**: a caller that keeps a table beside its compound — the collision's tile of placements, one compound of every piece on the tile — can then say what was met (a tree, a rock, a wall) without a second query; `scene_collision`'s `describe_hit` is that table's reader ([scene_collision](scene_collision.md#what-a-module-can-ask)). `RayHit` grew to 56 bytes (from 48); `ShapeHit` took the word its padding had (56).

## A sphere of any radius

**`cast_sphere(start, radius, sweep, &hit)`** sweeps a sphere the call makes on its stack — Jolt's `SphereShape`, embedded so its reference count never frees it — and never puts it in the shape table, where `cast_shape` sweeps a shape the table holds. **Why**: a game module asks with whatever radius its animal has, and a shape made for each would change the ids every later shape is given (the collision's proxies and compounds are adopted into the table as the walker's ring moves, and a replay must make the same ones). The answer is `cast_shape`'s: the deepest point, the normal from the hit body towards the sphere, the fraction along the sweep, and the child.

## What a shape overlaps

**`overlap_shape(shape, transform, hits, mask)` and `overlap_sphere(center, radius, hits, mask)`**
(roadmap S23; built and run in `msvc-debug` 2026-12-23) list every rigid body the shape touches where
it stands: each once, sorted by `BodyId`, with the child of its compound the shape is deepest in
([Which piece a cast hit](#which-piece-a-cast-hit)). They return true when there is any. The list is
emptied first and keeps its storage, so a caller that asks every tick allocates once. The mask is the
casts', and as there the collision table is not consulted. The sphere is the call's own and makes no
shape, for [the reason `cast_sphere`'s is](#a-sphere-of-any-radius).

- **Sorted, because the backend's order is its tree's**: which body a query meets first depends on
  how the broadphase was last rebuilt, and an answer a game acts on in order would carry that.
- **A mesh or a heightfield is no shape to ask with** (false): it is a surface with no inside, and
  the backend has no test of one surface against another. As the body met it is found wherever its
  surface is touched, from either side; a shape wholly behind the surface and clear of it touches
  nothing.
- **Asked on the world's own thread, between steps**, as the casts are: it reads the body table and
  takes no lock on it.
- **Soft bodies are not listed**, since no `BodyId` names one.
- The shape is asked about relative to its own place, as a cast is
  ([Far from the origin](#far-from-the-origin)).

## Constraints

Roadmap S23; built and run in `msvc-debug` 2026-12-23. Four kinds of joint between two rigid bodies,
or between one and the world: **fixed** (a weld), **distance** (a rod where the two lengths are
equal, a rope where the smaller is zero), **hinge** and **slider**, the last two with limits and a
motor. `World::create_constraint` takes any of the four descriptions of
[`constraints.h`](../../domain/physics/include/domain/physics/constraints.h) and gives a
`ConstraintId`.

**An end is described in its own body's frame** — the frame its shape's points are in, whose origin
`body_transform` returns — so nothing in a description is a world coordinate, and the backend's
centre-of-mass frame stays the module's business. A null second body is the world: then
`ConstraintEnds::world_anchor`, a `WorldPos`, says where, and the second body's axes are the world's.
**An angle and an offset are of `a` seen from `b`**: a door is `a` and its frame `b`. A hinge reads
zero where the two normals line up and wraps at half a turn.

**A constraint to the world is one to a body of its own.** The backend offers a fixed body for this,
but it stands at the origin and holds the anchor as a float from there, which at 420 km puts a hinge
up to 1.6 cm from where it was asked for. The module makes a static body with no shape at the anchor
instead, whose position is a double. It is outside the body table and the broadphase, so it takes no
place in `max_bodies`, changes no other body's id, and nothing can meet it.

**What destroying does.** Destroying a body destroys its constraints first, in the order of their
handles, whichever end it was; so does the debris pool when it recycles a piece. `contains` answers
false for their ids from then on, and nothing makes them again when the body is made again: that is
its maker's to do ([bodies](bodies.md#joints-and-tiers) has the case of a tier). Each body has a
list threaded through its own constraints, so this reads those and no others, and making one costs a
walk along the two bodies' lists. The lists' heads are an array of their own, by the body's slot,
and not a field of the body's 32-byte entry, which `read_transforms` reads for every body it is
asked about and which would have grown to 40 for something only these calls want. Destroying,
disabling, enabling or driving a constraint wakes both ends, since what held them has changed;
making one does not, so a scene that is built asleep stays asleep. A disabled constraint keeps its
handle and still costs the backend a look a step; one that is off for good is better destroyed.

**What is refused**, rather than left to the backend, which asserts or does nothing: a body that is
gone (`NotFound`, which is not the null that means the world), two ends neither of which can move
(`Unsupported`), and as `InvalidArgument` a body held to itself, an axis or a frame with no
direction, limits that leave out the pose they are measured from or that are equal (a weld), and a
motor that is on and names no force. **A motor names its force** (newtons for a slider, newton metres
for a hinge) because the backend's default is unlimited, and an unlimited motor throws whatever it is
attached to. A velocity motor drives at a speed; a position motor is a spring to a place inside the
limits, given as a frequency and a damping ratio.

**Connected bodies still collide** when their layers do, so a door's edge must clear its frame. The
backend can switch one pair off through a collision group, and the module gives bodies none: a group
is a word on every body and a table to own, which belongs with ragdolls ([What is not wrapped
yet](#what-is-not-wrapped-yet)).

**How well a joint holds.** The step moves each body along a straight line and then pulls the joint
together, twice taking back a fifth of what is left. A point `c` metres from the centre of a body
turning at `w` leaves by `c (w dt)² / 2` a step, and what stays is 1.78 times that: 3.6 mm for a
metre-long rod falling through the bottom of its swing at 60 Hz (3.3 measured), and a quarter of
that at 120 Hz or with two `sub_steps`. `tests/constraint_tests.cpp` holds each case to that
arithmetic.

**A hinge thrown at its limit comes off it again**, at a twentieth of its speed: a rod thrown at
3 rad/s stopped within a step's turn of the limit and then drifted back at 0.145 rad/s, to 0.15 rad
inside it 90 steps after the throw (`msvc-debug`, 2026-12-23). The backend starts each step from the
last one's impulses, so the blow is not resolved in one step's iterations, and nothing pushes the
rod back. The limit still holds: pressed onto it by a motor, the rod rests there. The limit and the
held point pull against each other, so an error there shrinks to about 0.947 of itself a step and
not to 0.64.

**What it costs.** A world with no constraint steps exactly as it did: the backend's list is empty
and no job is added. The table is `WorldOptions::max_constraints` long (1,024 by default) and
allocated by `init`; past it `create_constraint` answers `LimitReached`, and `WorldStats` says how
many are alive (`constraint_count`) and how many calls were refused (`constraints_refused`). The
joints themselves are the backend's allocations, one each, and one more for an anchor in the world.
The heads of the bodies' lists are eight bytes for each slot the body table has had to make. The
cost of a step is
`physics.step.hinged_pairs_1000` in the bench: not measured yet.

## How hard two bodies met

Roadmap S176, 2026-12-24; its cost is not measured. **A `Begin` carries `ContactEvent::approach_speed`**:
the speed the two were closing at along the contact's normal, m/s, taken in the backend's callback,
which runs before the solver answers. Read from the bodies after the step it would be what the
contact left them, which is about nothing. It is the largest over the pair's touching parts, never
below zero, and zero on a `Persist` or an `End`. A step of gravity is in it: a body that only
settled can say 0.16 m/s at 60 Hz, and a reader of impacts leaves that out by a threshold of its
own ([contacts](contacts.md#a-contact)). It costs each new contact two point velocities and a dot
product, and it took the event's last padding: 80 bytes as before.

## Sensors

Roadmap S23; built and run in `msvc-debug` 2026-12-23. **A body with `BodyDesc::sensor` set reports
what it touches and pushes nothing**: the trigger a door, a checkpoint or a pressure plate is made
of. Its events are the contact events every body has — `Begin` once, `Persist` a step, `End` once,
in the same sorted buffer — with `ContactEvent::sensor` set, so a caller that plays impacts skips
them and one that watches triggers reads nothing else.

**Which bodies it reports is its layer's row of [the layer table](#the-layer-table)**, and of the two
one must be dynamic, or the sensor must be met by a kinematic body — so a kinematic sensor and a
static body say nothing of each other in any layer:

| The sensor's layer | Reports |
|---|---|
| `Static` | `Moving`, `Debris` |
| `Kinematic` | `Moving`, `Debris` |
| `Moving` | `Static`, `Moving`, `Debris`, `Kinematic` |
| `Debris` | `Static`, `Moving`, `Kinematic` |
| `Query` | nothing: that layer is never simulated |

- **A static sensor against a static body reports nothing**, whatever either is made of: the level a
  trigger stands in is not news.
- **A static sensor is the cheap one, and it forgets sleepers.** The backend looks for contacts from
  the bodies that are awake, so a crate that comes to rest inside a static sensor and falls asleep
  gives an `End`, and a `Begin` when it wakes. A trigger that must go on knowing what is in it is a
  kinematic body in `Layer::Kinematic`, which stays awake and finds sleepers too, at the price of a
  look every step; one that only asks now and then is an overlap query.
- **It is still in its layer for queries.** A ray or an overlap that may see `Static` finds a static
  sensor, and a caller's mask cannot tell it from a wall. The character is the exception: the backend
  walks it through sensors.
- **It is found where bodies stand at a step's start**, so a body that crosses the whole sensor
  within one step is not reported: at 60 Hz, 10 cm of sensor and body together is missed above 6 m/s.
- A mesh is a surface, so a mesh sensor reports what crosses it and not what is inside. Destroying a
  sensor ends its contacts without an `End`: there is no handle left to name.

## Why nothing from Jolt is public

[ADR-0026](../adr/0026-deformable-volumes-first-class.md) decision 3 says replacing the solver
must not change the asset format, the binding data, the LOD policy, or the renderer path. A
header that exposed `JPH::BodyID` or `JPH::Vec3` would make every consumer a Jolt consumer and
that decision unenforceable — the abstraction would exist on paper and be violated at the first
call site that found it convenient.

There is a second, more immediate reason. Jolt's headers change shape with the flags its library
was compiled with (`JPH_DOUBLE_PRECISION`, `JPH_OBJECT_LAYER_BITS`, the `JPH_USE_SSE4_2` family,
`JPH_CROSS_PLATFORM_DETERMINISTIC`), and a translation unit that sees a different set than the
library did produces link errors or, worse, silently different layouts; Jolt guards this with a
version id that fails at startup. Keeping every `#include <Jolt/...>` inside this module's `src/`
means exactly one set of translation units has to agree, and `engine_physics` is the only target
that links `Jolt`.

The public surface is therefore core/math (`Vec3`, `Quat`, `Transform3`, `Aabb3`, `WorldPos`,
`DVec3`), core/time's `SimTick`, core/containers handles, `std::span`, a `Status` enum, and the
module's own `BodyTransform`.

## The layer table

Five layers ([05 §5.11](../plan/05-simulation.md#511-integration-notes)). Each is one Jolt object
layer, so the object-layer pair filter is `layers_collide()` from `types.h` verbatim and there is
no second table to keep in sync.

| | Static | Moving | Debris | Kinematic | Query |
|---|---|---|---|---|---|
| **Static** | — | yes | yes | — | — |
| **Moving** | yes | yes | yes | yes | — |
| **Debris** | yes | yes | — | yes | — |
| **Kinematic** | — | yes | yes | — | — |
| **Query** | — | — | — | — | — |

The reasoning per empty cell: two static bodies never move, so testing them is pure cost. Two
kinematic bodies would both refuse to respond, so a contact between them can only produce jitter.
**Debris never collides with debris** — that is the line in plan 05 §5.11 that makes a hard-capped
debris pool affordable, because rubble piling on rubble is quadratic in the pile for an effect
nobody inspects. Static against kinematic is off for the same reason as static against static: a
moving platform sliding along a wall resolves nothing. `Layer::Query` is collision geometry that
exists only to be asked about — cover volumes, aim probes — and simulating it would be a bug, not a
feature; it is still found by the casts and the overlaps when the mask includes it. A trigger that
says who came in is a body of another layer with the sensor flag ([Sensors](#sensors)).

Broadphase layers are coarser, because each one is a bounding-volume tree and the point of having
more than one is that the tree holding the world's static geometry is not rebuilt because a crate
moved. There are four: `Static` and `Query` share one (neither moves), and `Moving`, `Debris`, and
`Kinematic` get one each because they move in bulk and are queried by different sets of layers.
The object-vs-broadphase filter is derived from `layers_collide()` at compile time rather than
written out, so the two can never disagree.

Queries take a `LayerMask` and ignore the collision table entirely: what a body is *simulated*
against and what a raycast is *allowed to find* are different questions.

## Determinism

Two things are called determinism here and they are not the same.

**The build property.** Jolt's `CROSS_PLATFORM_DETERMINISTIC` is on. It sets `/fp:precise` on
MSVC and `-ffp-contract=off` elsewhere and disables the FMA paths, so the same source produces the
same simulation on a different compiler, configuration, OS, or architecture. [05 §5.10](../plan/05-simulation.md#510-determinism-and-replay)
budgets about 8% for it; measured here on `msvc-release` it is **1.6% to 3.6%** — 2.43 ms against
2.39 ms for a step of the 1000-box bench, 942 µs against 909 µs for the soft cube at eight
iterations. It is on now rather than later because turning it on changes every hash a replay or a
lockstep session has ever recorded, and the day that becomes expensive is the day it is needed
([ADR-0016](../adr/0016-multiplayer-readiness.md)).

**The per-world flag.** `WorldOptions::deterministic` is Jolt's `mDeterministicSimulation`: it
sorts contacts and islands so the result does not depend on the order jobs happened to finish in.
Leaving it on is what makes the 1-worker and 8-worker runs agree bit for bit.

Neither of them covers the *callbacks*. Jolt calls the contact listener from whichever worker
solved the island, so the order events arrive in is a scheduling artefact. The module records them
into a per-worker bucket (lock-free: one bucket per performance worker plus one for every other
thread, since the stepping thread executes jobs too while it waits on the barrier) and then, on
the stepping thread, merges, sorts by the backend's own body and sub-shape indices, and collapses
each (pair, phase) run to its first entry. That is what makes "begin is reported once per pair" a
property of the buffer rather than of the caller's bookkeeping, and it is why no game code ever
runs on a physics worker.

The determinism test builds the same 64-body scene twice on one `jobs::JobSystem`, gives one world
a concurrency of 1 and the other 8, steps both 600 times, and compares the transforms with
`memcmp`. It also checks that the two worlds really did split their work differently, because
otherwise the comparison would prove nothing. Ten hinged pairs thrown on the ground are compared the
same way at 1 and at 4 workers, some with limits and two with motors. The backend solves constraints
in the order they were made (by priority, which the module leaves alone, and then by their place in
its list), and destroying one moves the last into its place, so the order is a function of the calls
and of nothing else.

## Far from the origin

**The backend is built in double precision, and a point in the world is a `WorldPos`**
([ADR-0053](../adr/0053-world-positions-are-f64-and-the-gpu-sees-none.md), 2026-10-05). Until then
Jolt was single-precision and every position here was a float32, so 420 km out a body, a ray's
origin and a character's feet stood on a 3.1 cm grid: a 240 Hz walk's 6 mm step along x was lost
outright, and the owner's sprint 22° off an axis went straight down the axis
([far from the origin](../experiments/far-from-origin-2026-10-04.md), Part 2). Jolt's double mode
keeps positions in double (`RVec3`) and does its collision arithmetic in floats relative to a base
near the bodies involved, which is the engine's own rule: float32 for local frames. So:

- **What is a point is `WorldPos`**: `BodyDesc::transform` and every body-transform read and write
  (`BodyTransform`, a `WorldPos` and a quaternion, no scale), `cast_ray`'s origin, `cast_shape`'s
  start, `RayHit`/`ShapeHit`/`ContactEvent::position`, `SoftBodyDesc::transform`, and the
  character's feet (`create`, `teleport`, `feet`, `eye`, `CharacterState::position`). Conversions
  to and from the backend copy doubles and never round (`src/backend.h`).
- **What is a vector or local stays `Vec3`**: velocities, impulses, gravity, normals, extents, a
  ray's direction and a sweep (which carry the query's length), a shape's own points (a mesh's
  vertices, a hull's points), a compound child's `Transform3`, and a heightfield's
  `local_offset` and scale — **a heightfield is placed by its body**, so a tile far out is a body
  at its corner holding a field of small numbers ([scene_collision](scene_collision.md#far-from-the-origin)).
- **A caller who wants world points as floats names the frame.** `read_soft_body_vertices` and
  `soft_body_bounds` take an origin and answer relative to it, formed in double from the body's
  position; a null-body `SoftAttachment::local_point` is given in the frame the soft body was
  placed in (the frame its rest vertices are in), not in the world.
- **The shape cast is asked relative to its own start** (the backend's base offset), and its hit is
  added back in double: asked relative to the origin, its point would have been a float far out.

**What a far test holds to.** Each runs the same scene by the origin and moved whole to 419,072 m
(the owner's distance), 10,000 km and 1e8 m, every authored offset a whole 1024th of a metre so the
site plus it is exact in f64, and compares positions from the site. f64 is not the same bits under
translation — a sum rounds at the size of the result, 58 pm at 419 km, 1.9 nm at 10,000 km and
15 nm at 1e8 m — so a simulation carries a rounding forward, and each bound below is what was
measured on MSVC (2026-10-05) with a margin; a float32 build fails each by its whole step.

| Case | 419 km | 10,000 km | 1e8 m | Held to |
|---|---|---|---|---|
| A ray onto a sloped heightfield: fraction and normal | same bits | same bits | same bits | equal |
| The ray's point, from the site | 0 | 0 | 0 | one f64 step at the site per axis |
| A sphere cast down onto it: fraction, point | same bits, 0 | same bits, 0 | same bits, 0 | equal, two f64 steps |
| A sphere dropped on it, 150 steps rolling down | 0.14 nm | 0.31 µm | 3.8 µm | 0.1 mm |
| The hundred-box stack, 600 steps to sleep | 2.1 µm | 2.1 µm | 2.1 µm | 0.1 mm, rotations to 1e-4 of a unit dot, the same sleeping count |
| The scripted walk, 2,400 steps at 240 Hz | 78 pm | 0.88 µm | 6.6 µm | 0.1 mm, the same 963 steps in the air |
| A rod swinging 600 steps on a hinge to the world (2026-12-23, `msvc-debug`) | 52 nm | — | — | 0.1 mm, and its held end as close to the anchor as by the origin |

The stack's 2.1 µm is the same at every site and is the solver's float arithmetic meeting a
different last bit somewhere in 600 steps of a hundred contacts, not a function of the distance;
the walk's grows with f64's step. (`tests/query_tests.cpp`, `rigid_body_tests.cpp`,
`character_tests.cpp`.)

**What it costs** is measured in
[world-positions-physics-2026-10-05](../experiments/world-positions-physics-2026-10-05.md), and
summarised in the performance notes at the end of this page: at most 7% of a step by the origin,
and, far out, a broadphase cost that grows with the distance — nothing at 419 km, twice at
10,000 km.

## Jolt's build flags, and what goes wrong without each

Jolt's CMake is written to be the top-level project. Every option in [`cmake/EnginePhysics.cmake`](../../cmake/EnginePhysics.cmake)
is there because the default breaks something:

| Option | Default | Set to | What the default does |
|---|---|---|---|
| `OVERRIDE_CXX_FLAGS` | ON | OFF | Replaces `CMAKE_CXX_FLAGS_DEBUG`/`RELEASE` wholesale, discarding the preset's flags and Debug's iterator checking. |
| `USE_STATIC_MSVC_RUNTIME_LIBRARY` | ON | OFF | Builds Jolt against `/MT` while the engine is `/MD`: two C runtimes, two heaps, `LNK2038`. |
| `CPP_RTTI_ENABLED` | OFF | **ON** | Compiles Jolt `-fno-rtti`. Our `JobSystemWithBarrier` subclass is compiled with RTTI, and under the Itanium ABI a polymorphic base with no typeinfo symbol is an undefined reference at link time — the exact case AGENTS.md's "RTTI stays on everywhere" rule exists for. |
| `USE_AVX2`, `USE_AVX`, `USE_LZCNT`, `USE_TZCNT`, `USE_F16C` | ON | **`ENGINE_CPU_BASELINE`** | `target_compile_options(Jolt PUBLIC /arch:AVX2)` — **PUBLIC**, so whatever Jolt decides reaches every target that links physics. So it does not decide: these follow the tree's own baseline ([ADR-0031](../adr/0031-minimum-cpu-x86-64-v3.md)), which is on at `v3` and off at `v2`. `USE_SSE4_1`/`USE_SSE4_2` stay on at both. |
| `USE_AVX512` | ON | OFF | AVX-512 is never a baseline ([ADR-0031](../adr/0031-minimum-cpu-x86-64-v3.md)): it is dispatch-only, and Jolt has no dispatch. |
| `USE_FMADD` | ON | OFF | Contraction is what `CROSS_PLATFORM_DETERMINISTIC` costs, and Jolt ignores this option when that one is on. It stays off at every baseline rather than following it, because a switch that reads as if it did something and does not is worse than one that is off. |
| `INTERPROCEDURAL_OPTIMIZATION` | ON | OFF | LTO on one static library in a tree that does not use it produces objects the other half's archiver cannot read. |
| `ENABLE_ALL_WARNINGS` | ON | OFF | Judges Jolt's code with `-Wall -Werror`. Its headers are SYSTEM here; its sources are not ours to fix. |
| `GENERATE_DEBUG_SYMBOLS` | ON | OFF | Adds a second `/Zi` on top of the preset's and an `/DEBUG` exe-linker flag in Jolt's directory scope. |
| `FLOATING_POINT_EXCEPTIONS_ENABLED` | ON | OFF | Unmasks FP exceptions during the step *and* switches on `Vec3`'s "keep W equal to Z" bookkeeping in every vector operation. |
| `DEBUG_RENDERER_IN_DEBUG_AND_RELEASE`, `PROFILER_IN_DEBUG_AND_RELEASE` | ON | OFF | Compile a debug renderer and a profiler into every build that is not "Distribution". The engine draws with its own renderer and profiles with Tracy. |
| `USE_ASSERTS` | OFF | ON in Debug | Jolt ships with asserts off everywhere, including the configuration developers actually run. One of them, `JPH::Mutex`'s check that a thread does not lock what it holds, is a data race to ThreadSanitizer, and is suppressed there by name rather than switched off, until the pin moves to Jolt 5.7.0 or later, where the owner's id is an atomic ([what to run](../ci/what-to-run.md#sanitizers), T436). |
| `JPH_USE_DX12`, `JPH_USE_VK`, `JPH_USE_MTL`, `JPH_USE_CPU_COMPUTE` | ON | OFF | Jolt 5.6 ships a GPU hair solver whose shaders are compiled with `dxc` at build time, and the Vulkan path adds `find_package(Vulkan)`. Requiring the Vulkan SDK to build physics would break every machine without one. |
| `ENABLE_OBJECT_STREAM` | ON | OFF | Compiles Jolt's text/binary object stream for its own sample assets. The engine serializes through schemas ([ADR-0007](../adr/0007-schema-code-generation.md)). |
| `DOUBLE_PRECISION` | OFF | **ON** | Keeps every body's position, a query's origin and a character's feet in float32: 3.1 cm steps at 420 km, where the owner's walker lost motion ([ADR-0053](../adr/0053-world-positions-are-f64-and-the-gpu-sees-none.md); [Far from the origin](#far-from-the-origin)). On for every preset and both baselines, with no option to turn it off, and `src/jolt.h` refuses to compile without `JPH_DOUBLE_PRECISION`. |

Two things bit hard enough to be worth naming:

- **`/Ob1`.** With `OVERRIDE_CXX_FLAGS` off, Jolt is compiled with the preset's flags, and CMake's
  `RelWithDebInfo` uses `/Ob1` — inline only what is marked `inline`. Jolt's hot loops are built
  out of small unmarked helpers, and the difference is not marginal: a step of the 1000-box bench
  with no job system cost **6.70 ms with `/Ob1` and 2.43 ms with `/Ob2`**, and the soft cube went
  from 7.9 ms to 0.94 ms. The fix is `/Ob2` on the `Jolt` target alone, in `RelWithDebInfo`; the
  preset is left as it is for the rest of the tree.
- **Include order.** `<Jolt/Jolt.h>` must precede every other Jolt header (it selects the SIMD
  width and defines `JPH_NAMESPACE_BEGIN`), and the engine's clang-format sorts includes inside a
  block, where `Jolt/Core/...` comes before `Jolt/Jolt.h`. The rule therefore lives in one header,
  `src/jolt.h`, which everything under `src/` includes first, instead of in a comment that the
  next `tools/dev.ps1 format` would quietly undo.

Also worth knowing: shape geometry inside Jolt is stored relative to the shape's centre of mass,
so `Shape::GetLocalBounds()` on a hull built from points in [0, 1] reports [-0.25, 0.75].
`World::shape_bounds` adds the centre of mass back, so bounds come out in the frame the caller
gave the points in.

## Memory, and the one limit that is not a limit

`WorldOptions` carries the hard caps ([ADR-0017](../adr/0017-no-hidden-limits.md): the limits that
exist are visible, in one struct). The per-step scratch arena is derived from them by
`temp_allocator_size_for()` — the dominant term is one 480-byte Jolt `ContactConstraint` per
configured contact constraint — because it is a number nobody can guess and getting it wrong used
to abort the process: Jolt's plain `TempAllocatorImpl` asserts on overflow. The module uses
`TempAllocatorImplWithMallocFallback` instead, so an underestimate costs an allocation in the
middle of a step rather than a crash. `temp_allocator_bytes` of 0 means "derive it"; anything else
overrides.

## The job adapter, and why the step drains the queue

Jolt's jobs run on `core/jobs`' performance pool through `src/job_adapter.h`, a
`JPH::JobSystemWithBarrier` subclass of about sixty lines. Jolt asks for four things — allocate a
job, free a job, queue one or many, and say how many ways it may split its work — and the
interesting part, the barrier, is `JobSystemWithBarrier`'s: the barrier owns the completion
semaphore, executes ready jobs on the thread that is waiting, and is the only place that blocks.
So no pool worker ever blocks; the thread that called `step()` is the one that waits. The
alternative was Jolt's own `JobSystemThreadPool`, which would stand a second set of threads
beside the engine's pinned pools and let the OS decide which of the two gets a P-core
([11 §11.5](../plan/11-performance-principles.md)).

**A backend job lives in a fixed-size free list, and two things hold references to it.** The
queue holds one from `QueueJob` until the job has run, and the barrier holds one until
`WaitForJobs` retires it. That is Jolt's design and the adapter follows it. What Jolt's own
thread pool also does, and what the adapter missed, is *empty the queue*: because the barrier
executes ready jobs on the waiting thread, a job is routinely finished while a queue entry for
it is still outstanding, and that entry keeps the `Job` object alive. `JobSystemThreadPool`
sweeps its own queue when it stops its threads; this adapter's queue belongs to
`jobs::JobSystem`, which outlives the world, so nothing ever swept it.

The consequence was not a slow leak but a **machine-dependent** one. The live-job count became a
function of how fast the pool drained relative to how fast steps were queued, and the stepping
thread does much of a step's work itself inside the barrier wait, so it finishes steps faster
than an oversubscribed pool retires the leftovers. On an 18-core box the backlog never grew; on
a four-vCPU CI runner it exhausted the 2,048-job list inside half a second (`assertion failed:
index != cInvalidObjectIndex`) and, when it did not, left the free list short at shutdown
(Jolt's `mNumFreeObjects == mNumPages * mPageSize` assert, which is what the Debug bench smoke
run tripped on). In Release the second one is worse than an assert: a leftover job runs against
a deleted adapter.

**So `World::step` drains.** The adapter counts the jobs it hands to the pool on a
`jobs::Counter`, and `drain()` is one `JobSystem::wait` on it, called after
`PhysicsSystem::Update` returns and again from the adapter's destructor. `wait` from the
stepping thread *helps* the pool rather than spinning on it, so the drain pops the leftovers
itself instead of waiting for a worker to get round to them, and the jobs it waits for have
already run — the wait is microseconds. The live-job count is now bounded by one step's worth,
which is what the free list is sized for. `WorldStats::backend_jobs_pending` is that counter, and
it exists so that "a step leaves nothing behind" is a number a test reads rather than an outcome
it hopes for.

**Reproducing it takes taking the race away.** The regression test holds the pool's only worker
in a spin job for the duration of the steps, so every entry a step queues is guaranteed to still
be there when `Update` returns. Without the drain that is an immediate, machine-independent
failure — 17 jobs outstanding after one step of the 64-body scene at a concurrency of 1, and
Jolt's free-list assert on the way out. On an 18-core box neither the exhaustion nor the
shutdown assert reproduces at all, with or without four-core affinity, which is precisely why
this reached CI. A second, looser case runs 300 steps through a deliberately small pool at 1, 2,
and 4 workers, which is the shape the failure actually took.

One corollary: a job system with **no** performance workers is now treated as no job system at
all. Before the drain, such a world limped along because the barrier ran everything on the
stepping thread; with the drain it would wait forever for a queue nothing can empty. `init`
substitutes inline execution and the behaviour is the documented one.

The lesson generalizes past this module: **a fixed-size pool whose occupancy depends on how fast
another component drains is not a pool with a limit, it is a race with a limit.** Bound the
occupancy at a point you control — here, the end of the step — rather than sizing for the worst
scheduling you have happened to see.

`WorldOptions::max_backend_jobs` makes the size visible in the options struct with the other
caps ([ADR-0017](../adr/0017-no-hidden-limits.md)); 0 means the backend's own worst case
(`JPH::cMaxPhysicsJobs`, 2,048) and is what every caller should use. It exists as an option so
that the regression test can make the pool small enough — 256 — for exhaustion to be reachable
in 300 steps, at 1, 2 and 4 workers. A step needs roughly `10 + 8 * worker_count` jobs, so a
pool below that is not a small pool but a broken one, and running out is a hard failure rather
than Jolt's own sleep-and-retry: it means the world was configured with fewer jobs than the
backend needs, which is a configuration bug and not something to spin on.

## Soft bodies, and how they map onto ADR-0026

`SoftBodyDesc` is the *backend surface* that ADR-0026's `DeformableVolume` is expected to sit on,
not the abstraction itself. A cage arrives as particles plus constraints, with no statement about
where it came from, how it is bound to a render mesh, or which LOD tier it is running at:

| ADR-0026 concept | Here |
|---|---|
| cage topology | `vertices`, `edges`, `volumes`, `faces` |
| material parameters (stiffness, damping) | per-constraint `compliance`, per-body `linear_damping`, `friction`, `restitution` |
| attachment: free, bone, rigid body, static collider | `SoftAttachment{vertex, body, local_point, kind, follow_rate}`; a null `body` is a fixed world point |
| closed volume with pressure | `faces` plus `pressure` (refused without a surface to measure over) |
| per-tick solve against a contact set | `World::step`, with `iterations` as the cost knob the tier table turns |
| particle-and-shell cage (v1 kind) | `build_cloth_sheet` |
| adaptive lattice (v1 default kind) | `build_lattice_volume` — the generated version differs only in element size |

The word "compliance" is the only XPBD-shaped thing in the interface, and every position-based or
finite-element solver can honour it (0 is a hard constraint; larger is softer, in metres per
newton).

### The two attachment kinds, and why there are two

Attachment is implemented without a Jolt constraint kind at all: the step writes the attached
particle's velocity and nothing else, so a new kind is a new formula in `World::step` rather than
a new backend feature.

| Kind | Inverse mass | Velocity each step | What it is |
|---|---|---|---|
| `Rigid` | forced to 0 | covers the whole gap to the anchor | the particle form of `MoveKinematic` |
| `Spring` | the caller's | steered `clamp(follow_rate * dt, 0, 1)` of the way towards that | a stiff spring, not a weld |

`Rigid` was the only kind at first, and it is the right one for a cage element that is *inside*
the rigid structure it hangs on — a lattice cell that falls inside a bone must not be pushable
out of the bone. It is the wrong one for everything else, for a reason [05 §5.14](../plan/05-simulation.md#514-deformable-volumes)
states outright: "'bound' is a stiff spring rather than a weld, so flesh lags a fast bone instead
of tracking it exactly". A zero-inverse-mass particle does not lag, does not carry momentum, and
cannot be pushed by contact — which also means that "no element passes through the core", E19's
own pass criterion, would have been true by construction rather than measured. That is what made
the second kind necessary rather than merely nice, and E19's fixture uses both: `Rigid` for the
cage vertices inside a bone capsule, `Spring` for the shell just outside it.

`Spring` steers the velocity rather than adding a force to it, so it cannot ring the way an
accumulating spring would: at `follow_rate * dt >= 1` it degenerates exactly to the `Rigid`
formula with the mass kept, and below that it is a critically damped position servo. A rate is
in inverse seconds because the thing being chosen is "how fast does this close the gap", which is
what a content-side stiffness in kPa ([07 §7.10](../plan/07-content-pipeline.md#710-deformable-volume-assets))
has to be converted into anyway; converting it is the deformation system's job, a level up.

Two properties are worth knowing before reading a lag number. A `Rigid` attachment on a
constant-velocity anchor sits **exactly one step of travel behind it**, because the velocity is
computed from where the anchor was when the step began and the anchor moves during that same
step; that is `move_kinematic`'s own behaviour and not a defect. And a `Spring` attachment's lag
is *not* monotone in `follow_rate` once the cage's inertia is in play — a gentler servo keeps
more of the particle's previous velocity, which in steady state is closer to the anchor's than a
"cover the whole gap now" correction the solver then partly undoes. Pick a rate by what the
motion looks like, not by assuming stiffer tracks better.

**Deliberately not here, because ADR-0026 puts it a level up:** cage generation from a signed
distance field, layers and their boundary behaviour, adhesion, damage as constraint edits,
simulation LOD, strain output, and the binding to render vertices. **Not here because the backend
does not do it yet:** soft-against-soft contact (deferred by ADR-0026 — the pair count is
quadratic in the interacting set), skinning a cage to a skeleton (`SoftBodySharedSettings`'s
skinned constraints), per-vertex contact filtering (every particle collides with every body its
layer meets, so a surface one attachment slides on is a surface every node contacts), and
soft-body contact events (the rigid contact listener does not see them). Per-region materials need
nothing: every constraint carries its own compliance, which is how the tissue soft body gives each
cell its own ([below](#a-soft-body-from-a-tissue-region)).

### How wide one cage's solve can go, and why it is not the worker count

`SoftBodySharedSettings::Optimize()` runs when a soft body is created, and it is not optional:
the backend asserts on settings with no update groups, and without it the whole cage would be one
serial group. What it does is partition the cage's **vertices** greedily and spatially into
batches of at most `SoftBodyUpdateContext::cVertexConstraintBatch` — 256 — and put each batch's
constraints in its own update group, with the constraints that straddle two batches in a single
trailing group. The solve then takes one group per thread and runs the trailing group once the
parallel ones are done.

So **the width of a cage's constraint solve is `ceil(vertices / 256)`, a property of the cage,
and adding workers past that buys nothing.** A 512-particle cage is a two-wide solve on a
36-thread machine. That number is the one thing to know before sizing a cage, and it is the
reason [E19](../experiments/e19-lattice-cage.md) recommends more small cages over one large one;
`soft_body_solve_width(vertex_count)` reports it, and the batch size is mirrored in
`soft_body.h` and pinned to Jolt's by a static assertion in `src/soft_body.cpp`, because the
group array itself is private to the backend and a mirror that drifted would be worse than no
mirror at all.

Two consequences that are easy to get backwards:

- **The backend's solve jobs are not per cage.** `PhysicsSystem` creates `GetMaxConcurrency()`
  of them and each takes the next available constraint group from *any* active cage, so eight
  one-batch cages fill eight threads where one eight-batch cage would not. `Optimize` is what
  makes that possible and the reason it is called at creation rather than lazily.
- **A worker with nothing to claim spins.** A solve job that finds no group yields and retries
  until the step's iterations are done, so workers past the width are not idle, they are busy
  doing nothing. On a pinned pool that is worse than not asking for them.

`WorldStats::soft_body_solve_jobs` and `soft_body_solve_workers` are what turn "does it actually
spread?" into a number: the job adapter tags the backend job that runs the constraint solve
(matched by its name, since Jolt keeps job names only with its profiler compiled in) and records
the set of performance workers that have executed one. The parallelism test asserts the count is
non-zero, which is also what pins the job name against a future Jolt renaming it.

Vertices are never reordered by `Optimize` — Jolt says so where it sorts the constraints, that
reordering vertices "would be much more of a burden to the end user" — which is why attachment
indices, face indices, and `read_soft_body_vertices` indices all stay valid across it.

`build_lattice_volume` uses the six-tetrahedron Kuhn decomposition — the one Jolt's own cube
fixture uses — rather than the five-tetrahedron alternative. The five-tetrahedron split has to be
mirrored in every other cell to stay conformal, and a cell whose orientation is wrong inverts
under compression and turns the cage inside out instead of pushing it back; that failure took a
while to recognise because it looks like a solver explosion rather than a topology bug.

### `iterations` is a sub-step count, not an iteration count

`SoftBodyDesc::iterations` is Jolt's `mNumIterations`, and Jolt's soft body **integrates positions
inside each one**: it applies gravity and damping, moves every particle by `v * dt_sub`, solves
the constraints, and closes with `v = (x - x_prev) / dt_sub`, where
`dt_sub = collision step dt / iterations`. So it is an XPBD sub-step, not a Gauss-Seidel sweep,
and `World::step(dt, sub_steps)`'s own `sub_steps` multiplies it: eight iterations at two
sub-steps is **sixteen position solves a tick**, at a sub-step of 1/960 s.

The name is Jolt's and this module keeps it, but three things follow that the name hides, and all
three cost time to rediscover:

- **A constraint's compliance is divided by `dt_sub²`, not by the step's `dt²`**, so raising
  `iterations` makes every constraint *effectively stiffer per solve* rather than merely
  better-converged. That is why E19 measured raising iterations turning recoveries into failures
  while raising sub-steps did not, and why 16 iterations at 2 sub-steps diverges with a compliance
  that 8 at 2 is comfortable with ([E19](../experiments/e19-lattice-cage.md)).
- **Anything the engine does to a cage per `World::step` is once per `iterations × sub_steps`
  solves**, which is the trap the strain clamp's velocity correction fell into (below).
- **Cost is linear in it**, exactly, which is what makes E19's cost model one multiplication.

### The strain clamp, and why it is not a constraint

[ADR-0029](../adr/0029-deformable-volume-budgets.md) decision 4 makes `SoftBodyDesc::max_strain`
— [plan 07 §7.10](../plan/07-content-pipeline.md#710-deformable-volume-assets)'s
`limits.max_strain`, which that table has always described as "a per-element clamp the solver
never exceeds" — into something that is actually enforced. Before it, E19 measured held stretch of
1.76 to 2.41 against an authored limit of 1.5, a transient peak of 2.81, three cages taking a
permanent set at two thirds of their volume, and one diverging outright.

**It is a clamp and not a constraint, and that is the whole design.** A constraint is a thing the
solver negotiates with compliance; the cage already has one of those per edge and E19 shows it
losing the argument with a kinematic plate by a factor of two. A limit is a thing that is true
when the step is over. So it runs in `World::step`, after `PhysicsSystem::Update` has returned, on
the stepping thread, over the backend's own `mEdgeConstraints` — the backend's rest lengths rather
than a copy, because a copy is 16 bytes an edge of duplicate state that can drift from what the
solver actually used.

Four properties, each of which was measured rather than assumed, and each of which went against
the first guess at least once:

| Property | Why |
|---|---|
| **Symmetric in strain.** A limit of 0.5 means a length between half and one and a half times rest. | The compression half is the one that stops a tetrahedron going inside out, which is the mechanism behind every failure E19 recorded. Measured against a stretch-only clamp on the whole press grid: stretch-only is cheaper (2–3 sweeps against 7–15) and recovers the same eighteen of twenty configurations, but it lets **1 to 21** free particles through the rigid core against the symmetric clamp's **0 to 5**, and that is a pass criterion while sweep count is not. |
| **Position-only, velocity-consistent at the *step's* dt.** `v += dx / dt`, not `dx / dt_sub`. | Matching the solver's own per-sub-step velocity identity looks right and is wrong: the correction is up to 32 times larger, overshoots, and 343 elements at 16 iterations and 2 sub-steps goes from recovering to diverging. The clamp is not inside a sub-step — it runs once a step and removes what a whole step accumulated — so the step is the interval its correction belongs to. At the step's dt and with no velocity correction at all the grid is indistinguishable; the correction is kept because it is the one that cannot leave the stretch's energy in the velocity. |
| **Sweeps until the worst edge is inside the limit to one part in a thousand**, capped at 16. | Projecting one edge moves the particles its neighbours share (a lattice particle carries eighteen edges), so one sweep is not enough. Exiting on "a sweep corrected nothing" never fires under load — the solver re-stretches what the last sweep pulled in, forever — and burned all sixteen sweeps on every hold tick of E19's press, 370 µs a tick at 512 elements. The tolerance is the number the module's strain test asserts, so the guarantee the code makes and the one the test checks are the same sentence. |
| **A cage that asks for no limit pays nothing.** | No rest lengths are kept and no pass runs ([plan 11 §11.10](../plan/11-performance-principles.md)). |

**Cost: `edges × sweeps × 4.3 ns` a step, and the sweep count is reported.** Under E19's press
that is **17 µs for ADR-0029's 216-element default cage (2 sweeps) and 326 µs for a 512-element
one (14.6 sweeps)** — 4% and 27% of their respective ticks, which is a second and independent
reason for the small default. A settled cage exits on its first sweep and costs nothing measurable
(E19's 20-second sustained load is within 0.3% of the unclamped run).

**What the clamp cannot do.** It keeps a cage inside a press a material could survive; it does not
make a cage survive a press it cannot. A kinematic plate is infinitely heavy, so a
displacement-controlled press driven past what the limit allows leaves the projection with two
demands it cannot satisfy at once, and it is the clamp that loses. Measured on a stiff 64-element
cage: driven to 70% of its height it leaves **0** inverted cells against 63 unclamped, at 60% it
leaves 50, and at 50% and 40% it leaves slightly *more* than no clamp at all.
`SoftBodyBudget::strain_clamp_saturated` is how a caller sees that happening.

### The velocity limit

`SoftBodyDesc::max_velocity` is [plan 07 §7.10](../plan/07-content-pipeline.md#710-deformable-volume-assets)'s
`limits.max_velocity` (m/s, default 20 in the asset's table and in `tissue::SoftBodyOptions`), which
nothing read until C50 (2026-11-18). **Two places clamp, and both are needed.** The backend clamps
every particle's speed once its update's sub-steps are done (Jolt's
`SoftBodyCreationSettings::mMaxLinearVelocity`, 500 m/s unless the desc names a limit); the strain
clamp then runs and adds `dx / dt` to the particles it moves, so it clamps every particle again
after its sweeps. Measured on the module's case (a 27-particle lattice hung from its top face under
thirty gravities, strain limit 0.5, MSVC): with the backend's clamp alone the fastest particle left
a step at 0.83 m/s against a limit of 0.25; with the second pass, at 0.25. Falling free, the same
lattice reaches 441 m/s in 90 steps with no limit and 2 with a limit of 2. The pass scales a
velocity, so its direction is kept, and touches nothing under the limit. **What it costs**: one
length a particle a step, only for a cage with both limits; a cage with neither pays nothing,
and nothing is kept per particle. It bounds how fast an element leaves, not where it ends up
(that is the strain clamp's job, above), so it is the guard against one bad step — a fast bone,
a deep contact — flinging an element across the world. A negative or non-finite limit is refused
as a negative strain limit is.

### Volume preservation is authored, and the conversion knows the cell size

`volume_compliance_for(preservation, cell_size, stiffness)` in `domain/physics/deformable.h` is
[ADR-0029](../adr/0029-deformable-volume-budgets.md) decision 3. The header carries the
derivation; the reason it exists is E19's least expected result, and it is worth stating plainly
because it will catch the next person too:

> **A volume constraint's compliance is not an edge constraint's.** XPBD weighs compliance against
> the sum of inverse masses times the squared constraint gradient. An edge's gradient is a unit
> vector; a tetrahedron's volume gradient is an **area**. At a 6 cm cell those are four orders of
> magnitude apart, so the same 1e-4 that makes a stiff edge switches the volume constraint off,
> and the cage takes a permanent set at two thirds of its volume with no way back.

The conversion comes from the energy rather than from that ratio, which is what makes it a
material property instead of a tuning constant: the backend's constraint is on six times the
tetrahedron's volume, so equating `C²/2α` with a bulk modulus K's `K(ΔV)²/2V₀` gives
`α = 36·V₀/K`, and for a cubic cell of side h that is `6h³/K`. **Compliance therefore goes as the
cube of the cell size**, and E19's own rule of thumb — "half the element size wants half the
compliance" — is the wrong law; it came from the conditioning ratio rather than from the energy.
The authored 0..1 weight scales the material's own bulk modulus, `K = (E/3)·p/(1−p)`, so p = ½ is
a material with Poisson's ratio 0, p → 1 is incompressible and a hard constraint, and p → 0 has no
volume preservation at all.

The sanity check that says the model is describing reality: E19 found 1e-8 by hand, and at its
5.71 cm cell that is a preservation of 0.63 at plan 07's default 200 kPa stiffness, a volume an
author would write. Its hand-picked edge compliance of 1e-4 is not that material: the edges
beside that volume make a Young's modulus of about 810 kPa on the mean (C51, below).

### An edge's compliance from a material

Roadmap C51 (2026-12-23) wrote the edge counterpart of that conversion and measured it. **The
paragraph above used to say that 1e-4 is a Young's modulus of 175 kPa at that cell, and so that
the hand-tuned fixture and the plan's defaults were one material; they are not.** 175 kPa reads
an edge as a rod of the cell's cross-section, `α = 1/(E·h)`, which counts a cell's three axis
edges and none of its ten diagonals. Counted whole, 1e-4 at 5.71 cm is a mean shear modulus of
315 kPa, and with E19's 1e-8 volume compliance about 810 kPa of Young's modulus on the mean and
480 kPa pulled along an axis.

**The count.** An edge of stiffness k = 1/α and rest length l₀ under a small strain ε stores
`k·l₀²·(d·ε·d)²/2` along its direction d, so a lattice's elastic constants are a count of its
edges. A cell of side h of the lattice `build_lattice_volume` makes owns, after sharing with its
neighbours, three axis edges (twelve, each shared by four cells), six face diagonals (**both**
diagonals of each face, each shared by two cells) and four body diagonals (**all four**). With
stiffnesses kₐ, k_f and k_b for the three kinds, and K_v the bulk modulus the volume constraints
hold (the K of `volume_compliance_for`):

    C11 = (kₐ + 2·k_f + 4·k_b/3) / h + K_v
    C12 = (     k_f + 4·k_b/3) / h + K_v
    C44 = (     k_f + 4·k_b/3) / h

The lattice is isotropic when `C11 − C12 = 2·C44`, which is `kₐ = k_f + 8·k_b/3`. So:

| | compliance | what it makes |
|---|---|---|
| `edge_compliance_for(p, h, E)` | one number, `9 / (5·μ·h)` | the **mean** of the five independent shears is μ; the shear modulus on the axes is 1.30 μ and across the diagonals 0.56 μ (a Zener ratio of 7/3, whatever the number) |
| `lattice_edge_compliance_for(p, h, E)` | per kind: axis `7 / (11·μ·h)`, both diagonals `7 / (3·μ·h)` | isotropic, shear modulus μ, Young's modulus E |

The candidate the tissue page offered, an edge coefficient of 5μ/2, is the same rule (the edges of
a cell sum to 15/2 of μV₀) on a different mesh: it is the axis edge of the Kuhn mesh, which has
one diagonal a face and one a cell. This lattice has every diagonal, so its one-number coefficient
is 5μ/9, **a factor of 9/2 smaller**; that factor is the row's answer to "is 5μ/2 the constant".
Compliance goes as **1/h** at a fixed material, where the volume one goes as h³.

**Which μ.** The authored stiffness is a Young's modulus, and the lattice's bulk modulus is the
volume constraints' `K_v = (E/3)·p/(1−p)` *plus* the edges' own 5μ/3 (a central-force network has
Poisson's ratio ¼ by itself; `volume_compliance_for` does not take that share off, as tissue's
cage does with `K − 5μ/3`). So μ is the root of `E = 9Kμ/(3K + μ)` with `K = K_v + 5μ/3`, that is
`5μ² + (3K_v − 2E)·μ − E·K_v = 0`: 2E/5 with no volume preservation, E/3 at preservation 1,
0.354 E at the default 0.8 (`edge_shear_share`). With that μ the built lattice's Young's modulus
is the stiffness that was authored. What the pair of conversions does **not** give is the authored
*bulk* modulus: the lattice's is K_v + 5μ/3, 385 kPa at the defaults where `(E/3)·p/(1−p)` says
267, and its Poisson's ratio 0.413 where the preservation alone would say 0.375. Taking the edges'
share off the volume constraint is a change to `volume_compliance_for`, which moves every built
body, and is C77's to decide.

**The skin.** The count is per cell, so an axis edge on a face of a block carries half an interior
one's stiffness and one on the block's own edge a quarter. The one-number builder gives every edge
the same compliance and so leaves a skin as stiff as an interior edge's four cells, and the
block's stiffness then depends on how many cells it was cut into. `build_lattice_volume` taking a
`LatticeEdgeCompliance` scales each edge's compliance by the cells an interior edge of its kind is
shared by over the cells this one is (2 or 4 for an axis edge, 2 for a face diagonal, on the
skin); the one-number form scales nothing and builds what it always built, to the bit.

**The published models, and what is not in them** (both papers read 2026-12-23, against the
derivation above).

- *The compliance* is XPBD's: Macklin, Müller and Chentanez, *XPBD: Position-Based Simulation of
  Compliant Constrained Dynamics*, MIG 2016. Its equation 5 gives a constraint C the energy C²/2α,
  so an edge's α, with C = l − l₀, is 1/k in metres per newton. The time step is no part of the
  material: it enters in the solve, as α/dt² beside the particles' inverse masses. The rest length
  enters through the count alone.
- *The count* is Kot, Nagahashi and Szymczak's, *Elastic moduli of simple mass spring models*, The
  Visual Computer 31 (2015), 1339–1350, on a cubic lattice with these three kinds of spring. Their
  bulk modulus of a spring network, Σ k·l₀² / 9V (equation 19), is over one cell
  `(kₐ + 4·k_f + 4·k_b) / 3h`, which is (C11 + 2·C12)/3 above less K_v. Their two isotropic
  networks (section 3.2) are the two ends of `kₐ = k_f + 8·k_b/3`: axis and face springs alike with
  no body springs, and axis springs with body springs at 3/8 of them. They give a lone cell a
  quarter of an axis spring and half a face one, which is the skin's rule, and Poisson's ratio ¼.
- *Not in either*: the volume constraint beside the springs, and so which μ; the one number that is
  right on the mean; and the choice k_f = k_b. Those are derived here, and the patch test is what
  holds them.

**The patch test** (`tests/edge_compliance_tests.cpp`, fixture `tests/lattice_patch.h`): a 0.40 m
block at 2, 4 and 8 cells a side, plan 07's default 200 kPa and 0.8, both conversions, pulled and
sheared on the backend by ±1% of the stiffness and read off the least-squares affine fit of its
particles. Both loads are self-equilibrated and nothing is pinned: the pull is on both x faces, so
the middle plane is a held face on rollers (a pinned face would also stop the block narrowing and
add the grip's stiffness to the material's), and the shear is the four tractions of a pure shear
stress, which is simple shear up to a rotation the strain does not see. The same numbers came out
of `linux-clang-debug` and `linux-gcc-release`, digit for digit as printed.

| cells (h) | E measured, Pa | against 200,000 | G measured, Pa | against 70,755 | Poisson (counted 0.4133) |
|---|---|---|---|---|---|
| 2 (20 cm) | 199,896 | −0.05% | 70,783 | +0.04% | 0.4151 |
| 4 (10 cm) | 199,076 | −0.46% | 70,670 | −0.12% | 0.4147 |
| 8 (5 cm) | 198,370 | −0.82% | 70,621 | −0.19% | 0.4141 |

The same material at every cell size, to under a percent. The contrast, through the one-number
builder every built body uses today (one load at +1%, the continuum's tractions):

| cells (h) | 1e-4: E, Pa | 1e-4: G, Pa | `edge_compliance_for`: E, Pa | `edge_compliance_for`: G, Pa |
|---|---|---|---|---|
| 2 (20 cm) | 267,364 | 142,136 | 211,409 | 111,825 |
| 4 (10 cm) | 388,522 | 260,742 | 157,445 | 102,691 |
| 8 (5 cm) | 639,143 | 488,255 | 133,045 | 97,152 |
| an unbounded lattice | goes as 1/h | goes as 1/h | 114,040 | 91,719 |

The fixed constant is 2.4 times the Young's modulus and 3.4 times the shear modulus at 5 cm that
it is at 20 cm (four by the cell, less what the skin gives the coarse block). The one-number
conversion takes the cell out and leaves the skin and the anisotropy: its block falls towards the
unbounded lattice's 114 kPa along an axis as the skin thins, 43% under the authored stiffness,
with the shear on the axes 30% over. **One compliance cannot represent the law on this lattice;
the three numbers and the shared skin can**, which is why the builder gained the overload.

**The bounds, and where each comes from.**

- *The solve.* The backend projects its constraints one after another inside a sub-step, each
  seeing the ones before it already applied. At rest that leaves an error of the order of
  `β = (E/ρ)·dt²/h²`, the square of how far a sound wave gets in a sub-step over the cell. Mass is
  the fixture's to choose (a static modulus does not depend on it), so each cell size takes the
  density that makes β 0.02, and the cases hold every measured modulus within β of the authored
  one and the three cell sizes within β of each other. The residue in the table is that term: at
  4 cells, β 0.02 measures 0.995 of E and 0.999 of G, and β 0.08 measures 0.981 and 0.996 (a
  case); at 8 cells E fell 0.8%, 1.5% and 3.0% at β 0.02, 0.04 and 0.08 (measured once, no case).
  **This is what a cage should expect at the default tick**: at tissue's 1000 kg/m³ and 200 kPa,
  60 Hz at two sub-steps of eight iterations is β 0.022 for a 10 cm cell, 0.087 for 5 cm and 0.35
  for 2.5 cm, so below about 5 cm the same material at two cell sizes differs by the solve and not
  by the conversion, softer where the cell is finer. (The lattice builder's particles all weigh
  1 kg whatever the cell; a cage that means a density sets its own inverse masses.)
- *The loads.* A traction is each surface particle's share of its face. **A lattice with body
  diagonals and Kuhn tetrahedra is not in equilibrium under the continuum's tractions alone**: a
  sheared cell's body diagonals pull two corners of each z face in and push the other two out, by
  `k_b/(3·C44·h)` of a cell face's traction (1/7 here), and a cell's six tetrahedra put a third of
  a face's pressure on each corner its diagonal joins and a sixth on the other two, where the
  edges put a quarter on each. Both patterns cancel wherever cells meet and are left over at the
  block's eight corners. The table above is under the lattice's own loads, corner loads included,
  where the affine state is its equilibrium at any cell size (the fit's residual is under 1% of
  the displacement). Under the continuum's tractions alone the corners warp and the block reads
  softer: the shear modulus 67,964, 69,737 and 70,367 Pa at 2, 4 and 8 cells (−3.9%, −1.4%,
  −0.5%; a case holds the order), the Young's modulus 198.4, 198.9 and 198.4 kPa (measured once
  with paired loads; within a percent and not resolved from the solve's term). That −3.9% at two
  cells is the model's and nobody's bug: a block two cells thick is mostly corner.
- *The strain.* A spring network's stiffness changes with strain at first order (0.2% between +1%
  and −1%), so the loads are paired and the strains averaged. Smaller strains do not measure
  better: the backend's positions are floats, a particle 0.2 m from the block's middle resolves
  15 nm, and a block whose step-by-step motion is a few of those stalls short of its equilibrium
  (1% short at 8 cells and 0.4% strain).
- *The one-number rows* are held to a bracket: the unbounded lattice's modulus by the count
  above, and that times `(n/(n−1))²` for n particles a side, the skin counted whole.

**How the fixture pulls with a known force**, since the world has no per-particle force: a
`Spring` attachment adds `(gap/dt − v)·follow_rate·dt` to its particle's velocity a step, so an
anchor a kilometre away along the force with a tiny rate is a constant kick, `F = m·gap·
follow_rate/dt`, that the block's millimetres change by a part in a million (a case checks the
acceleration on free particles). Two things about the backend follow from making that exact, and
both would mislead the next measurement: the kick lands once a step, so the fixture steps at
**one iteration** and 1/960 s, the default tick's own sub-step; and the backend damps a
particle's velocity after a step's impulse or gravity is in it and before it moves the particle,
so at rest only `(1 − damping·dt)` of a force reaches the constraints, a quarter less at the
damping that settles the coarse block, which the fixture divides out.

`bench.physics`'s `physics.patch.settle/2`, `/4` and `/8` time one default tick of the loaded
block at tissue's density.

### What a tick spends on deformables

`WorldStats::soft_body_budget` is [ADR-0029](../adr/0029-deformable-volume-budgets.md) decision 1:
**wall clock on the performance pool per tick, not a sum of per-worker CPU time**. The distinction
is not pedantry — E19 measured eight cages running 6.45× faster together than one after another,
so a CPU-time sum would price the arrangement the engine wants as if it were the worst one.

Three things go into the number: the world's own attachment pre-pass, the backend's soft-body
phase, and the strain clamp. The middle one is the interesting one to measure, because it happens
on threads this module does not own.

**How the phase is timed.** The job adapter already tags each backend job with its stage
(`src/job_adapter.h`). The window **opens** when the first job of a soft-body stage is queued and
**closes** when the job that kicks the next collision sub-step is queued, or when `Update` returns
for the last one. Those two events bracket the phase because the soft-body jobs are the last thing
in a collision step and it is the soft-body finalize job that removes the next step's last
dependency. **Measuring the queue rather than the execution is the point**: a queue is something
the adapter owns and an execution is not — `JobSystemWithBarrier`'s barrier runs ready jobs on the
stepping thread without passing through the adapter's `run_job`, so a span built from execution
timestamps would silently lose whatever the stepping thread did, and how much that is depends on
the pool. The cost is one relaxed load per job queued and two clock reads per sub-step. Measured
against the whole step on E19's fixture, the window is 96–98% of it, which is the expected answer
for a world whose only body of consequence is a cage.

**How ambient and hero are split.** The total is measured; the split is modelled, and saying which
is which is the honest way to report it. The backend's solve jobs take the next available
constraint group from *any* active cage — that interleaving is exactly why eight cages cost less
together than one costs alone — so there is no per-cage wall clock to be had. Each active cage's
share is therefore proportional to its elements times its iterations, which is E19's cost model
and held to within 5% across its whole grid. A sleeping cage is left out, because the backend does
no work for it.

The report carries `ambient_ms` and `hero_ms`, how far each is past its budget, how many volumes
are flagged `hero` (more than one at a time is an authoring error, not something this module
refuses — refusing would break a tier transition that legitimately overlaps two for a few ticks),
and the strain clamp's sweep count. **The ambient overrun is the actionable number**: the tiers
above this module demote ambient volumes farthest-first until it is zero, and they never demote
the hero to fit a budget. A hero overrun is a content problem and is reported separately so it
cannot invite the wrong response.

The module holds no opinion about tiers and assigns none; it reports the number the tier logic
acts on. Per step and unsmoothed, because smoothing is the tier logic's decision and a number
that has already been smoothed cannot be un-smoothed.

### A soft body from a tissue region

The first caller that is not a test or an experiment is `domain/tissue`'s `soft_body.h`
([tissue](tissue.md#a-soft-body-from-a-runtime-region)): a tissue definition's `Runtime` region of
four-node cells — the runtime cage the content build derives from a certified reference body —
built as a `SoftBodyDesc` through this module's surface, unchanged. It is the evidence that the
surface is enough for an authored volume, and it found four things about the backend that are
written here because they are the backend's, and will catch the next caller too.

| The definition | Becomes |
|---|---|
| each cell | a `SoftVolumeConstraint`, compliance `36 V0 / (K − 5μ/3)` |
| each edge | a `SoftEdge`, compliance `l0² / (2 w)`, w = (5/4) Σ μ V0 over the cells sharing it |
| the materials | per constraint, from each cell's phases: `compliance` is already per constraint, so per-cell material needed nothing new |
| mass | `inverse_masses`, a quarter of each cell's density × volume to its corners |
| a fixed attachment | a `Rigid` `SoftAttachment` to the frame's static body, where the node rests |
| a sliding or unilateral one | contact with its target, a static `create_mesh` body |
| the load | `WorldOptions::gravity` |

Those are the XPBD forms of the tissue definition's declared energy `bulk-edge-v0` (a distance
constraint stores `C²/2α` with C = l − l0, the volume constraint with C = 6V − 6V0, the latter the
same equation `volume_compliance_for` rests on), so the declared (K, μ) are what the solver's
constraints stand for at small strain, for any cell shape.

**What the backend taught it**, each measured on the tissue tests' fixtures or the supine cage:

- **A `Spring` attachment sags under gravity by g·dt²/2 every step.** The pre-pass steers the
  velocity once a step and the particle keeps its mass, so gravity integrates during the step's
  sub-steps after the steering: a spring at the step rate settles 1.36 mm past its anchor at 60 Hz,
  whatever its rate. It is a servo's offset and not a spring's stretch, which is why the tissue
  soft body holds a fixed attachment `Rigid` until a stiffness-to-rate conversion that accounts for
  it exists.
- **Vertex-against-mesh contact is one-sided and ten centimetres deep.** Jolt collides a
  soft-body vertex with the nearest triangle of a mesh and treats one up to
  `CollideSoftBodyVerticesVsTriangles::sTriangleThickness` (0.1 m) *behind* that triangle as
  penetrating, projecting it onto the plane in one sub-step. A closed, outward-wound mesh is safe;
  an open surface must face the body, and one facing away teleports every node within 10 cm of it:
  the supine cage's support, oriented by the side its region's centroid is on — which for an open,
  curved surface is only as good as the centroid's nearest feature — had 135 of 256 nodes up to
  38 mm behind it and inverted 370 cells in one step. The tissue soft body orients a surface by the
  sign of the summed signed distances of all its nodes.
- **A vertex exactly on a mesh vertex or edge has no contact.** Its nearest feature is at zero
  distance, the contact normal is the zero vector, and the backend drops the contact
  (`normal.Dot(triangle_normal) > 0` fails): a node lying on a support built from the body's own
  nodes falls through it. The tissue soft body sets a contact surface back 10 µm behind itself.
- **A frictionless surface that ends at the body's edge lets it slide off.** A nearly
  incompressible block pressed onto a floor exactly its own size bulged over the floor's edge and
  never settled (0.7 m/s after 25 s); on a floor 20 mm wider it settled in 216 steps.

## Floating

Roadmap S157, first stage: built, and nothing in the engine calls it yet. **`apply_buoyancy`, once
before each `step`** (`buoyancy.h`), gives a body one step of the water's push and says what share of
it is under. The caller names the water, a surface plane and a velocity: this module knows no water.

- **The volume is the backend's**, exact for a sphere, a box, a convex hull and a compound of them
  that do not overlap (shared water counts twice). **A log is a hull**: the backend measures a
  capsule by its box, so one is refused.
- **A long body takes several pieces**, hulls cut along it, each on its own plane and current.
- **The impulses are ours**: the backend's drag never starts a body at rest, and its lift ignores
  the surface's slope.
- **A bob dies at 0.084 of critical**, a floating sphere's
  ([Kramer et al. 2021](https://www.mdpi.com/1996-1073/14/2/269)). With no added mass it takes 0.63 s
  and not the measured 0.76. A drag of 1 is a choice, between
  [a cube's 0.8 and a long box's 2.1](https://www.engineeringtoolbox.com/drag-coefficient-d_627.html).
- **A body's own `linear_damping` pulls towards the water**, not towards rest in the world, by the
  share the water holds (`damping_follows_water`, on), so one made with `BodyDesc`'s defaults takes
  the water's speed. Off, a metre raft is carried at 0.73 m/s in a current of 1, by arithmetic. The
  share is the volume under over the most the body needs under, its own or its weight of water's,
  whichever is less: whole for a raft half under, where the volume alone gives a half, and for a
  sunk stone, where the weight alone falls short. `angular_damping` stays towards rest.
- **Rocking dies by the same figure, SOURCE-OWED**, taken at the bob's rate and so no share of
  rocking's own critical damping. A round log must roll freely: its caller passes 0.
- **Two turns meet no water**: with one piece a turn about the surface's normal, and wholly under a
  turn about any axis. Only `angular_damping` stops them.
- **A floating body sleeps once it is still, not once it is near.** The backend's own test, half a
  second within 15 mm, passes a small bob that still moves and stops a rolling timber short of its
  rest. So the call restarts that half second while a body with any of it under moves faster than
  `rest_speed`, 5 mm/s (its spin counted half its box's diagonal out). Motion and not balance: lift
  never equals the weight of a crate standing on the bed, which would stay awake for good.
- **A sleeper wakes for no water**, risen or quickened. The caller calls `activate_body` **on the
  change**, never every tick, which restarts an awake body's half second and keeps all awake. In a
  current slower than `rest_speed` a drifting body sleeps and stops.
- **A body at rest in a slow current sleeps before it is carried**, unless it gains `rest_speed` in
  half a second: by arithmetic from about 0.10 m/s for a metre raft made with the defaults and 0.14
  for one with no damping, which goes as the root of the length along the flow over the drag.
  `carry_speed` is a speed of the water past the body that keeps it awake. It is 0, off: on, a body
  aground in moving water costs a solve a tick for good. That is not measured, and the default waits
  for it, in the stage that puts floating things in a scene.
- **One sub-step.** The lift comes at once and gravity in parts, so with more a body at rest floats
  a little high and never sleeps; take shorter steps, with the call before each.

## The character

`CharacterBody` (`character.h`, `src/character.cpp`) is plan 05 §5.11's "character controllers via
Jolt's": the backend's `CharacterVirtual` behind the engine's types, the way everything else in the
module is wrapped. It is the walker engine-view puts under its camera ([apps](apps.md#walking)), on
the static bodies [scene_collision](scene_collision.md) keeps round it, and it is the capsule every
later locomotion layer — the character rig's bone capsules, foot placement, footprints in the sand
— adds to rather than replaces.

**Why the virtual character, and why it is not a body.** A virtual character is not integrated by
the step: each tick it is *swept* through the world by queries against the bodies that are there,
slides along what it hits, climbs what is low enough to be a step, and stands on what is flat
enough to stand on. So it moves exactly when and as far as its caller says, on the caller's
thread, and no contact solver can push a player through a wall because a step was long. The
other kind — Jolt's `Character`, a rigid body with its rotation locked — is pushed by the solver
and would make the walk a function of the step's contact order. That is why `CharacterBody` is a
class of its own and not a `BodyDesc`: it has no body, other bodies do not see it (a character
that must push crates wants the backend's inner body, which is not wrapped yet), and
`World::step` does not move it. A caller with dynamic bodies steps the character before the world,
as the backend's own sample does. `World` names it a friend because the sweep runs through the
world's own narrow-phase queries and scratch arena, which live in `World::Impl`.

**The rules are a config, the tick is the caller's.** `CharacterConfig` carries the capsule (a
height, a radius — the capsule is lifted so the character's position is its **feet**, which is
what a caller means by where it stands), the eye height, walk and sprint speeds, the slope limit
past which it slides, the step height it climbs, gravity, a jump speed, a mass, and the fixed step
rate. Nothing in it is a tunable: a host fills it from its own (engine-view's `view.walk.*`), so
the module stays a function of what it is handed. `step(CharacterInput)` advances exactly
`1 / step_hz`: the simulation's tick, never a frame's duration, so the same inputs over the same
bodies land on the same floats at any frame rate. The input is a horizontal direction in **world
space**, at most unit length (a half-pushed stick walks at half speed), a sprint flag, a jump
flag, and since 2026-10-17 a `speed_scale` the configured speed is multiplied by (1 by default, the
configured speed to the bit; a game slows a tired character or hurries one past the configured
speeds through it, which the direction cannot, being held to unit length — engine-view's
`walker_set`, [apps](apps.md#the-game-contract)); the direction is a horizontal direction in world
space, at most unit length (a half-pushed stick walks at half speed), a sprint flag and a jump
press. It is not a heading: turning a yaw into a direction takes a sine and a cosine, and the C
library's are not the same function on MSVC and glibc, so that is the caller's (engine-view's
`fly_sin_cos`, a polynomial every compiler evaluates to the same bits).

**One step**, as the backend's own sample composes it, and each piece is there for a reason a
test holds:

1. **The velocity to sweep with.** On ground it can stand on, the character takes the ground's
   velocity (zero for everything static) and a jump, when pressed and not already rising, adds
   `jump_speed` upwards; anywhere else — in the air, on a face past the limit — it keeps its own
   vertical speed, which is what makes a fall a fall and a slide a slide. Then gravity for the
   tick, and the input's horizontal velocity on top, in the air too: a walker that cannot steer a
   jump is a worse walker, not a more physical one.
2. **The sweep** (`ExtendedUpdate`): velocity towards a steep face is cancelled first, so walking
   into a face past the limit gets nowhere; the capsule is swept and slides along what it hits; if
   it went from standing to not, and not upwards, it is swept down up to half a metre (or a step,
   if that is more) and put on the floor — which is what keeps it on a dune's lee slope instead of
   skipping down it in little falls; and if it moved less than asked for against something steep,
   it tries to step up `step_height`, over and down, which is the stair and the ruin's fallen block.
3. **Standing still on a slope holds.** Gravity projected on a slope's plane is a slide along it,
   a few centimetres a second on a gentle dune; so while the input asks for no movement, a
   contact with a static surface it can stand on zeroes the velocity the solver hands back
   (`OnContactSolve`). A face past the limit is exempt, which is what makes it slide there.
4. **Only the round bottom holds it up** (`mSupportingVolume`), so a contact on its side is a wall
   however the wall's normal leans; and a back face holds it up only if it faces sideways, so a
   two-sided ledge seen from below is a ceiling and not a floor.

**Ground that moves under it is its host's to carry** (2026-09-29). Nothing here knows that a static body was rebuilt somewhere else: the sweep finds the new one where it is. So a heightfield rebuilt lower leaves a standing character on the contact it had until something snaps it down, and one rebuilt higher closes over its feet — a heightfield's contact is one-sided, and the slope hold (3, above) zeroes the velocity the backend's penetration recovery would have pushed it out with — until, past the round bottom's centre, it falls through. A host that moves the ground moves the character with it, before the step, by `teleport`: scene_collision's `follow` carries a standing walker by the change of the ground under its feet and lifts one the ground has risen past ([scene_collision](scene_collision.md#the-walker-goes-with-the-ground)). The character itself did not change, and neither did its pinned hash.

**Its state is a plain struct that hashes.** `CharacterState` — feet (a `WorldPos`), velocity, the
ground's normal, where it stands (`Ground`: on ground, on steep ground, touching something that
does not hold it up, in the air) and the step count — is 64 bytes, pinned in the size table, and
`hash()` chains every field's bits after `create`, every `step` and every `teleport`. The
backend sorts a character's contacts by body id and sub-shape and, against other characters, by a
character id whose default is a process-wide counter: a replay's result would then depend on how
many characters the process had made before, so `CharacterConfig::id` gives each one its own.
Body ids are the world's and come out of its free list in creation order, so the same bodies made
in the same order give the same walk — which is why a host that streams bodies in and out round a
walker has to do it at fixed ticks and in a fixed order, never on a frame's schedule
([scene_collision](scene_collision.md#why-this-shape)).

**A step's contacts** (2026-12-23, roadmap W286). `contact_count()` is the backend's contacts for
the character where the last step left it (`CharacterVirtual::GetActiveContacts`): **one for every
triangle or convex piece of every body within the capsule's reach** — its padding and the
backend's predictive distance, about a decimetre — so a surface two bodies hold is counted twice,
and a host that holds one surface in several bodies ([scene_collision](scene_collision.md#a-triangle-has-one-tile),
on a seam between two tiles) counts with it. The backend sorts a step's contacts by body id and
then by the piece's id within the body, so their order is a function of the bodies and the order
they were made in; **at `contact_cap()` hits, the backend's 256, it merges contacts of one body
whose normals are within 2.5 degrees and, if that frees none, stops collecting**, and which contacts it
kept is then the broad phase's order, which is not a function of the world (the backend's own
comment at the sort says so). `contacts_capped()` is the backend's flag for the last collection.
All three only read: none is in `CharacterState` or the hash. `character: a step's contacts are
counted, one a body that holds the surface` stands a character on a slab (one contact) and on two
slabs in one place (two).

**Pinned.** The scripted walk in `tests/character_tests.cpp` — 2,400 steps at 240 Hz over a
heightfield with two walls and a raised slab, turning, sprinting, jumping six times and running
into things — hashes to **`6b70c6f467ae6192`** on MSVC, and the Linux container reproduces it with
Clang 18 (2026-10-05); the heightfield and the input are products
and sums only, so nothing but the backend's own arithmetic stands between the input and the hash,
and that is cross-platform deterministic ([Determinism](#determinism)). A change that moves it
changes every recorded walk, and says why in its commit. It was `4efdb83d1aa9a5c6` (reproduced by
the Linux container with Clang 18 and GCC 13) until 2026-10-05, when the backend became double
precision and the feet a `WorldPos` hashed as three doubles ([Far from the origin](#far-from-the-origin)):
the hash covers different bits, computed by different arithmetic. The same walk moved to 419 km,
10,000 km and 1e8 m is the far case above.

### Crouching

(2026-11-17, roadmap P54.) A character whose config names a `crouch_height` — a capsule of the same radius, shorter than standing and taller than the step — has **two capsules, both made at `create`**, and `CharacterInput::crouch` says, every step, which it wants. The stance is settled first in a step, so the sweep that follows is the stance's capsule:

- **Down is at once.** The shorter capsule stands on the same feet inside the taller one, so it fits wherever the taller one did, and `SetShape` is asked with no penetration check.
- **Up only where it fits.** Released, the character asks the backend to swap back with a penetration allowance of 1.5 times the physics settings' slop, the check the backend's own character sample makes before it stands; under a ceiling lower than `height` the swap is refused, the character stays crouched, `stand_refusals()` counts the step, and it asks again on the next. Nothing pushes it out from under the slab: a player who lets go under a low roof walks on crouched until there is room.
- **Crouched, the crouch's speed** (`crouch_speed`), sprint held or not, times `speed_scale`; `eye()` is the feet plus `crouch_eye_height`.

Making both shapes at `create` keeps a step allocation-free and keeps a session and its replay making the same shapes in the same order. **The stance is state**: `CharacterState::crouched` takes a byte of what was padding (the struct stays 64 bytes), and the hash folds it in with `ground` as `ground | crouched << 8`, so the stance is in the chain and a standing state hashes the same word it always did — which is why the scripted walk's pinned hash above did not move, and why a character that can crouch and never does is the same chain as one that cannot (the crouch case holds both). `tests/character_tests.cpp`'s crouch case, under a slab whose underside is at 1.4 m: standing stops at the slab's edge, crouched walks under it at 1 m/s with its eye at 1.1 m, a release under it is refused every step (30 of 30), and past the far edge it stands.

**What a step costs** is `physics.character.step` in the bench (below): the sweep is a handful of
shape queries against the bodies within reach. Over a 64 m heightfield among 200 static blocks,
walking, turning back and jumping, **5.72 µs a step** on `msvc-release`
(2026-09-28, median of seven repeats, best 5.68; the run started on a quiet machine and ended with
other processes at 16% of the CPU, so an upper bound): at engine-view's 240 Hz tick, 1.4 ms a second,
0.14% of one core.

## LOD policy and determinism stance

[ADR-0027](../adr/0027-additive-capabilities.md) asks every capability for both, in writing.

**LOD.** Rigid bodies exist for LOD0 and LOD1 entities only ([05 §5.11](../plan/05-simulation.md#511-integration-notes));
an entity demoted to LOD2 destroys its body and is reconstructed from its projection when it is
promoted, which is why `create_body`/`destroy_body` are cheap and handles are generation-checked
rather than pointers. The capability that does it, for the entities of a document, is
[bodies](bodies.md) (built and run in `msvc-debug` 2026-12-23).
Debris carries its own cap, which is a residency policy rather than a tier.
Soft bodies take their tiers from [ADR-0026](../adr/0026-deformable-volumes-first-class.md)'s
table (full cage, reduced cage, authored secondary motion, skinning only, none); this module
provides the knob those tiers turn — `iterations`, and the cage the caller hands it — and holds
no opinion about which tier an entity is in. The module never assigns a tier itself: tier
assignment is the deformation system's, above this layer. What it does provide, since
[ADR-0029](../adr/0029-deformable-volume-budgets.md), is the number that decides: the per-step
wall clock the deformable set cost, split between the ambient volumes the tiers may demote and
the one flagged `hero` that they may not, with how far each is past its budget.

**Determinism.** The world is part of the fixed-step sim and enters the sim hash. It reads no
wall clock, sorts its contacts and islands, and produces bit-identical results whatever worker
count it is given, on any compiler, configuration, OS, or architecture (see *Determinism* above).
The GPU is not involved at all: there is no derived GPU state here to read back.

## What is not wrapped yet

Ragdolls, vehicles, `SaveState`/`RestoreState` for rollback
([ADR-0016](../adr/0016-multiplayer-readiness.md)), scaled shape instances, collision groups and
sub-shape filtering (so two bodies a constraint joins cannot be told to ignore each other), the
backend's other constraints (point, cone, swing-twist, six-degree, path, pulley, gears), a hinge's
or slider's friction and springy limits, contact points from an overlap (it says which bodies, not
where), soft-body contact events, and Jolt's GPU hair solver. None of them needs the public surface
to change shape; each is an addition.

The character (above) is wrapped for a walker and no further: **not yet** its inner body (so
rigid bodies do not see it and it pushes no crate), character-against-character collision,
swimming (a change of shape is built: [Crouching](#crouching)), moving platforms beyond
what the backend's ground velocity already gives, its `SaveState` for rollback, and the character
rig's contribution — bone capsules, foot placement, footprints — which is a layer over the capsule
and not a replacement for it. NPC locomotion runs on nav links at LOD2 and has no controller there
([05 §5.11](../plan/05-simulation.md#511-integration-notes)); at LOD0/1 it would be this class.

**Testing.** `tools/dev.ps1 test -Preset msvc-debug -Filter physics`. The cases: a sphere
dropped on a static box comes to rest within the penetration slop and falls asleep; a hundred
boxes in ten towers of ten are still standing after 600 steps, with bounds on sideways drift and
on how far anything sank; a kinematic box pushes a dynamic one and stays behind it; contact
`Begin` is reported exactly once per pair with the normal pointing the documented way and the
user data carried along; the debris pool recycles its oldest piece at the cap; shapes are shared
and refuse to be destroyed underneath a body; a mesh shape refuses to be dynamic; the layer table
is symmetric and `Query` simulates against nothing; ray and shape casts report fraction, body,
position, and normal, and respect a `LayerMask`; a sphere rests at exactly one radius above a
flat heightfield and stays one radius off the surface while it rolls down a sloped one;
heightfields and hulls refuse grids and point sets the backend cannot build; a shape says what the
backend holds for it, a compound's shared children in bytes once and in triangles as placed; a
step leaves no job of its own in the queue even when the pool's only worker is held busy, three hundred steps
through a deliberately small backend job pool at 1, 2, and 4 workers recycle it many times over
and hand every job back by the time the world is destroyed, and a job system with no performance
workers behaves as none at all (the regression tests for the drain above, and the reason the pool
size is an option); the cloth and
lattice builders produce exactly the constraint counts they promise; a cloth pinned at two
corners sags, settles, and stays finite; a lattice cube pressed to 70% of its height by a
kinematic plate recovers more than 90% of it; a `Rigid` attachment holds its particle against a
hanging cage's own weight and sits exactly one step of travel behind a sweeping anchor while a
`Spring` one sags and lags further, and a `Spring` with no follow rate is refused; the
arithmetic of `soft_body_solve_width` matches the batch rule for the cage sizes E19 sweeps;
eight cages stepped on eight workers put the backend's constraint solve on more than one of
them, a world with no job system puts it on none, and two cages stepped 120 times with 1 and
with 8 workers give bit-identical particle positions; soft-body descriptions are validated
before the backend sees them; 600 steps with 1 and with 8 workers are bit-identical; the job
adapter runs backend jobs on `jobs::JobSystem` workers; and a world with no job system produces
the same answer as one with four.

Constraints, sensors and overlaps add theirs (run in `msvc-debug` 2026-12-23). In
`tests/constraint_tests.cpp`: a pendulum keeps the period of its length to within twice what its
swing and the step's integrator account for; a rod swinging on a hinge keeps its held end within the
bound [Constraints](#constraints) derives, by the origin and 419 km out; limits hold at both ends; a
velocity motor reaches its speed, one with too little torque gains exactly what its torque buys, and
a position motor arrives; a slider reads its offset and stops at its ends; a welded pair turns as
one, and shares a spin given to one of the two; an anchor holds on a body whose centre of mass is a
metre from its origin; destroying a body takes its constraints and no others, and their handles stay
stale; a body in a destroyed one's slot starts with none; letting go of a sleeping body wakes it; a
full table refuses one more, counts it, and holds what it had; and descriptions that make no sense
are refused. In `tests/query_tests.cpp`: a box falling through a sensor is told of once each way and
falls to the same bytes as without it, and an overlap finds three of five bodies in the order of
their ids, and asks with a compound as well. In `tests/determinism_tests.cpp`: the ten hinged pairs,
and the 64-body scene with the constraint table at none and at its default.

[ADR-0029](../adr/0029-deformable-volume-budgets.md) adds seven more, in
`tests/deformable_tests.cpp`: the volume-compliance conversion scales as the cube of the cell size
and reproduces E19's hand-tuned working point at E19's cell; the cage size verdicts are the ones
the content validator applies (the tissue definition's `region.cage_size` row reads
`cage_size_verdict()` directly, [tissue](tissue.md)) and the default cage is exactly one backend
solve group; **a cage
pressed to 70% of its height and released recovers to within 1% of its rest volume at three cell
sizes**, each built with the compliance the conversion returns for its own cell; a cage hung under
thirty gravities stretches past the authored limit without the clamp and sits at or under it with
it; **a stiff cage crushed 30% leaves inverted cells without the clamp and none with it** (that
test also records, in a comment, the press depth past which the clamp stops being able to help,
because a kinematic plate always wins); the budget report splits ambient from hero the way the
flags say and its overruns are the budget arithmetic; and a strain limit that is negative or at or
above 1 is refused. The divergence itself is measured where it happened — the E19 press grid, in
`msvc-release` — rather than in a unit test, because a test that waits for a NaN is a test tuned
to one machine's rounding.

Floating adds `tests/buoyancy_tests.cpp`: the waterline, the bob, a square timber corner up at half the
water's density and flat at 0.93 ([Anderson et al. 2022](https://arxiv.org/abs/2204.08991)), the
current's speed, pieces against the whole, what falls asleep and where, and one pinned state.

The character adds eight, in `tests/character_tests.cpp`, none of which needs a device: a config
that describes no capsule is refused (a radius over half the height, an eye over the crown, a
slope limit of 90°, no step rate, a second `create`); it stands on flat ground at its feet, with
its eye `eye_height` above them; **it follows a heightfield's surface** — eight seconds across a
bowl with a saddle in it, slopes to about 15°, every step on the ground and the feet between 0
and 5 mm off the surface as the backend triangulates it (the test allows 5 cm, which covers a
capsule's round bottom on a slope and the field's quantization); **a wall stops it** at its face
less its radius and the backend's 2 cm padding, walking, sprinting and jumping into it alike;
**it climbs a step under its step height and not one over it** (0.25 m climbed, 0.5 m stopped at
the face); **it slides down a slope past the limit and stands on one under it** — a second on a
25° ramp with no input moves it 0 m, on a 55° ramp 3.1 m downhill, walking up the 55° one gains
nothing and up the 25° one it climbs; a jump rises by v²/2g to within 1% and lands after 2v/g,
and a jump held in the air starts no second one; the scripted walk above hashes the same
twice, byte for byte, and to the pinned number; and the scripted walk moved to the three far sites
is the origin's to 0.1 mm ([Far from the origin](#far-from-the-origin)), as the hundred-box stack
and the ray, the shape cast and the rolling sphere are in `rigid_body_tests.cpp` and
`query_tests.cpp`.

A single 100-high tower is *not* in the suite, and not because it was awkward to write: it falls
over inside two seconds. That is a property of sequential-impulse solvers rather than of this
wrapper — the bottom box carries a hundred times its own weight and the residual error at the
base is amplified all the way up — and a test that asserted otherwise would be asserting a bug.
Ten towers of ten is the shape a game builds anyway, and it puts ten islands in front of the
solver instead of one.

The size table pins `BodyId`/`ShapeId`/`SoftBodyId`/`ConstraintId` at 8 bytes, `ContactEvent` at 80
(64, one cache line, until its point became a `WorldPos` on 2026-10-05; the user data still rides
inline, since the buffer is drained once a step and not walked in a hot loop; the sensor flag took a
byte of its padding), `RayHit` and `ShapeHit` at 56 (the same `WorldPos`), `OverlapHit` at 12,
`BodyTransform` at 40, the three cage-element structs, and `CharacterState` at 64 bytes (48 before
the feet became a `WorldPos`). The body table's entry, private to `src/`, is held to 32 where it is
declared.

**The bench.** `bench/physics_bench.cpp` is the step cost of the module's own fixtures (and, since
2026-09-28, of one character step, `physics.character.step`: [The character](#the-character); since
2026-10-05 the pile and the walk at the far sites too, `physics.step.boxes_1000_far` — the argument
is site × 100 + workers, the sites 1: 419 km, 2: 10,000 km, 3: 1e8 m — and
`physics.character.step_far`, [Far from the origin](#far-from-the-origin); and
`physics.step.hinged_pairs_1000`, a thousand pairs of boxes that touch nothing, its argument
hinged × 100 + workers, so 1 beside 101 is what the joints cost; smoke-run only, no figure yet);
beside it, `bench/e19_bench.cpp` is [experiment E19](../experiments/e19-lattice-cage.md) — a lattice cage
around a rigid two-bone core pressed to 30% of its depth and released, and the same cage under a
sustained load — which prints its own JSON lines so the whole experiment re-runs on another
machine from one command. Both live in `engine_physics_bench`; a benchmark argument is one
integer, so the E19 sweeps pack their dimensions into a decimal key
(`mode * 1e9 + elements * 1e6 + workers * 1e4 + iterations * 10 + sub_steps`). `mode` is the
control ADR-0029 added: 0 has both of its fixes in, 1 is the fixture exactly as the experiment
first ran, and 2 and 3 turn the strain clamp and the compliance conversion on one at a time. The
failing configurations run in all four **in the same session**, because a re-run on a different
day cannot otherwise tell "the fix did this" from "the machine was quieter this time" — which on
a shared desktop is a real alternative and not a rhetorical one. Under CTest the bench runs with
`--smoke`, and the E19 fixture reads that flag (`bench::smoke_mode()`) rather than the build type:
a four-a-side cage and phases twelve times shorter, because the release grid registers 54
variants and at full length they cost a billed CI runner a minute per run (11 s now).

**Performance notes.** `tools/dev.ps1 bench -Preset msvc-release -Filter "physics.*"`, measured on
an i9-10980XE (18 cores), `RelWithDebInfo`, cross-platform determinism on, **SSE4.2 baseline —
which is what `msvc-release` was until 2026-09-19 and is what `msvc-release-v2` is now**
([ADR-0031](../adr/0031-minimum-cpu-x86-64-v3.md)). One
machine settles layout and traversal decisions, not cross-machine defaults
([11 §11.8](../plan/11-performance-principles.md)). **This desktop is shared** — the owner runs GPU
jobs on it and other agents compile on it — so a measurement is worth what its record of the
machine's state is worth; the table below was re-taken on 2026-09-18 at a CPU load of 6–10% of 36
threads with the GPU idle, and it agrees with the 2026-09-17 run (in brackets) to within 1%:

**Machine state:** the rigid-body and single-cage rows were re-taken on 2026-09-18 with
`--require-quiet`, twice, on a machine that started and ended both runs below 10% others' CPU
([bench](bench.md#measuring-on-a-shared-machine)). The eight-cage row is the original and was
measured before the harness recorded anything.

| benchmark | 1 worker | 4 workers | 8 workers |
|---|---|---|---|
| 1,000 boxes | 2,367 | 1,070 | 750 |
| 1,000 boxes, no job system | 2,409 | — | — |
| 512-particle soft cube, 4 iterations | 489 | 598 | 641 |
| 512-particle soft cube, 8 iterations | 945 | 1,156 | 1,226 |
| 512-particle soft cube, 16 iterations | 1,857 | 2,277 | 2,401 |
| **8** × 512-particle soft cube, 8 iterations | 7,475 | 2,236 | **1,159** |

**The v3 build moves three of these rows, and not all the same way** ([ADR-0031](../adr/0031-minimum-cpu-x86-64-v3.md),
2026-09-19; the table above is the v2/SSE4.2 measurement and the rest of it has not been re-taken).
The 1,000-box step is **2,396 → 2,234 µs (−6.7%) at one worker** and **731 → 781 µs (+6.8%) at
eight**, which is not a contradiction but Intel's AVX frequency licensing on this part: one core
running 256-bit code boosts and eighteen do not. [E19](../experiments/e19-lattice-cage.md)'s
default 216-element cage tick goes **428 → 484 µs (+13.1%)**, and the 512-particle soft cube is
within noise (+1.7%). Jolt's own `USE_AVX2`/`USE_LZCNT`/`USE_TZCNT`/`USE_F16C` are what changed
with the baseline; `CROSS_PLATFORM_DETERMINISTIC` and `USE_FMADD` did not, so none of this changes
a simulation result.

Every row here but one is within 2% of the figure first recorded on this page, which is the
answer to "were those numbers taken on a loaded machine?" for the rigid-body path and for eight
of the nine cage variants: no, or at least not enough to matter. **The exception is the one-worker,
four-iteration cage, which was recorded as 878 µs and measures 489** — two quiet runs three
minutes apart agreeing to 0.6%, against eight neighbouring cells that reproduce. A single
outlying cell in an otherwise reproducing table is what a measurement taken beside somebody
else's work looks like, and it is the cell that carried the only apparent *speedup* the
single-cage rows had.

Microseconds per step. The box benchmark measures a *settled* pile with sleeping switched off: a
pile that is allowed to sleep costs nothing after a second and would make the number a measure of
the sleep heuristic. Scaling from one to eight workers is 3.2x, which is what a contact solver
that has to sort its islands for determinism looks like — the 1-worker and no-job-system numbers
being equal says the adapter itself, and the drain it does at the end of every step, cost nothing
measurable.

**The soft-body rows are the interesting ones, and they go the wrong way.** One cage is *slower*
on eight workers than on one **at every iteration count** — 489 → 641, 945 → 1,226, 1,857 → 2,401
— because a 512-particle cage is a two-wide solve (above) and the other six solve jobs spin
rather than help. (Until the 2026-09-18 re-measurement the four-iteration row appeared to gain
from workers; it was the one cell that did not reproduce, and the corrected number makes the
conclusion uniform rather than qualified.) Eight cages are
**6.45× faster** on eight workers than on one, and eight of them together cost **less than one of
them does** on the same pool — 145 µs a cage against 1,226. So the way to spend a pool on
deformables is *more cages*, not *bigger* ones, and a deformation system has to step its volumes
in one world for the backend to be able to interleave them at all.

Against the budget: E19 measures the T0 cage at **0.225 µs per element per iteration per
sub-step** — twice, five weeks apart, agreeing to 3% — so the 512-element cage at eight iterations
and two sub-steps costs **1.8 ms, more than ADR-0026's whole 1.5 ms budget for one volume**,
against the 40–120 µs plan 05 §5.14 estimated. That is what
[ADR-0029](../adr/0029-deformable-volume-budgets.md) acted on: the default T0 cage is now **at
most 256 elements** — one solve group — which costs **0.80 ms at one worker and 1.37 ms at eight**
at the same iteration and sub-step counts, and the budget is **1.5 ms ambient plus a 2.5 ms hero
allowance**, wall clock, reported per step in `WorldStats::soft_body_budget`. The strain clamp is
a further `edges × sweeps × 4.3 ns` — 17 µs on the default cage, 326 µs on a 512-element one. The
full grid, what it decides, and what still fails is in [E19](../experiments/e19-lattice-cage.md).

**Double precision** (2026-10-05, [ADR-0053](../adr/0053-world-positions-are-f64-and-the-gpu-sees-none.md);
[the measurement](../experiments/world-positions-physics-2026-10-05.md), before and after
interleaved on one machine, quiet at the start and upper bounds by the end) costs the 1,000-box pile
**+7.1% at one worker, +4.9% at four and nothing at eight**, and +15% with no job system at all;
the soft cube, the eight cages, E19's default cage tick and the character step are within 1%. The
rows above predate it. **Being far costs more than being double**: the same pile and walk 419 km out
cost what they cost by the origin, 10,000 km out twice that, and 1e8 m out seven to fifteen times,
which is the broadphase keeping every body's bounds as float boxes rounded outwards to a float's step
(the likely cause; not confirmed by a pair count). That is past ADR-0053's tenth for a world played
thousands of kilometres out, and its answer is the ADR's own — islands with local origins, under
the same types — which nothing here needs at the owner's 420 km.

Other hot-path decisions: contact recording is lock-free (a per-worker bucket, merged and sorted
once per step); `read_transforms` takes one pass over the caller's id array against the no-lock
body interface, so the renderer does not pay a lock per body; shapes are shared by handle with a
reference count, so a thousand instances of a mesh hold one copy of its triangles; and the debris
pool is a ring of handles, so recycling is one destroy at the head rather than a scan.
