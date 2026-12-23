# bodies (systems)

**Status (2026-12-22, roadmap S25).** Written, not yet compiled or run: every statement below is what the code is written to do, and no figure on this page is measured.

**Purpose.** A materialized entity with a `world::Transform` and a `bodies::Body` gets a rigid body in a physics world its host made, and the body's place is the entity's transform. `engine.bodies.PhysicsProp` records materialize into the two components, so a document that says "a box of this size, moving" has a box that falls, lands and rests in a headless world, and where it rests is written back to the document ([sim](sim.md#write-back)). It does not make joints, characters, debris or the scene's ground: those are [physics](physics.md)' and [scene_collision](scene_collision.md)'s, and may live in the same `physics::World`.

**Why this shape.** Nothing a document authored could fall: `domain/physics` had bodies and no entities, the materialized world had entities and no bodies, and neither may know the other ([ADR-0028](../adr/0028-ecs-and-persistent-store.md) seam 5 keeps physics free of the ECS). This is the bridge, a capability of its own, and it follows the materialization hooks rather than a query over the ECS because the hooks carry the two things a query does not: the **order** entities are made in, which is what makes two runs the same bytes, and the **tier** changes, which are when a body comes and goes. The physics world is borrowed and not owned because a scene's ground, its debris and its characters have to be in the same world as its props for any of them to meet.

**Owned data.** One slot for each followed entity (`Slot`, 112 bytes: the transform the entity and its body last agreed on, the record's id, the body's handle, what it was made from, its tier and flags), the map from record id to slot, and the table of shapes shared by exact parameters, each let go when its last user goes. It owns the bodies and shapes it made and removes them when it is destroyed. Entities are kept by `Id128`, never by a flecs id across ticks. A body's `user_data` is its slot's index, which is how `entity_of(BodyId)` names the entity in a contact or a ray's hit; it checks that the slot holds that very body, so a body another owner made in the same world is nobody's entity whatever number it carries.

**Installing it.** `install(SimWorld&, SimScheduler&, physics::World&)` once, outside a tick, before the first record with a `Body`; then `scheduler.add_hooks(system.hooks())` **after** the entity store's hooks, since this one finds the entity the first one made and returns no handle. The three things it is given outlive it. **From then on this system steps the physics world**, once a tick and by the entity world's own step (`SimWorld::step_seconds`), so its host must not: if both do, the world runs two steps a tick, at twice its speed, and the second step drops the first one's contact events.

## In engine-host

**Written 2026-12-22 (roadmap S144), not yet compiled or run.** A session's runtime world gets one `physics::World` and one `BodySystem` (`apps/engine_host/world_bodies.h`) with the first record that has a body, so a `PhysicsProp` in a session's document falls and rests under `session.run_headless` and its place is written back with the call's other write-backs. The host never steps the physics world, and never narrows the scheduler's tiers.

- **A session without a body pays one hook's test a record.** At the start the host registers `Body` and one row of hooks, after the entity store's, which asks each record whether its type maps to a `Body`. The first that does makes the physics world, by `World::init` whole (the backend's tables for the module's default limits, its scratch, its job pools and the arrays over them), installs the system and hands it that record and every later one. Before it there is no physics world, no system of this module in the tick, and `bodies` is null in the answer. Any materialization can be the one: `session.run_headless`, `session.materialize`, or a load's.
- **The systems join the scheduler between two ticks**, where a materialization is, and its next tick is planned with them. From that call on the answer's `systems` names the three, after `sim.write_back`, whose phase still comes after theirs, and `SimScheduler::schedule_hash` is another value, which no save holds. `steps` counts from there: in the call that made the world, that call's ticks when the record was there at its start, and the ticks since its tile came in when it streams.
- **Which tick the first body arrives on changes nothing that falls**: the world starts there, whatever the session ran before. It would be the same had the world stepped empty until then, which the module's own case holds, since the steps not taken are not missed.
- **Once made it stays for the session**, stepping empty when the last body's record is deleted. A session that wants none again is a new one.
- **Only the records are in it.** The host puts no ground, scene collision or debris there: a prop with no static prop under it falls for good. It never sleeps, so it is read back every tick and written to the document at every flush for as long as the session runs, and nothing stops it.
- **What a call reports** is the result's `bodies` ([protocol](protocol.md#sessionrun_headless-the-materialized-world)): the physics steps, one a tick; what was made, removed and woken since the call began, its materialization included; how many are awake; and the refused, all counted and the first 32 by record id listed with their reasons. A call of 0 seconds asks without ticking.
- **The limits are the physics module's defaults**, 10,240 bodies among them, and a prop past that is reported as `full`. The step runs on the thread that ticks the world.
- **Between two calls a body keeps its speed**, so a run made in two calls is the run made in one. Between a save and a load it does not ("What a body loses"): a prop that lay at rest lies still after a load, with nothing of it written, and one caught in the air falls again from there, from rest ("A record that says its body rests").
- **In a streamed world** a tile let go is no event (below): what sleeps on something in it, from the next tile, stays asleep in its place, and finds it there when the tile returns.

A host built without the capability compiles `world_bodies_off.cpp` instead: `bodies` is null and a `PhysicsProp` is an `unknown type` in the materialization report.

## The tick

| System | Phase | What it does |
|---|---|---|
| `bodies.push` | `Physics` | wakes the sleepers round whatever went or was moved, then sends each kinematic body to its entity's transform |
| `bodies.step` | `Physics` | steps the physics world once |
| `bodies.read_back` | `PostPhysics` | copies each active dynamic body's transform to its entity, clears or sets `Body.resting` and `rest_place` where the body woke or fell asleep, and marks each component it wrote modified so that write-back sees it |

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
| its shape, size, mass, friction, restitution or motion | it is removed and made again at the entity's transform, with no speed and awake |
| `resting`, `rest_place` | nothing, to a body that was made already: it is about the first one, and where it contradicts the body the world puts it right at the next flush |

The entity store rewrites every mapped field, so an edit of any kind also puts the record's position into the transform. With write-back at every tick the two are the same. **With a slower write-back an edit of a moving prop puts it back where its record last said it was**, at rest: the record is the authority and the edit is newer than what the world had not yet said.

**What rested on a thing falls when the thing goes.** The backend leaves a sleeping body asleep when what is under it is removed or put elsewhere, so a crate would hang where its table was. Each thing that is removed or moved by its record (never by a change of tier or a tile let go, below), whether or not it ever had a body, leaves a note of its place, and the next tick wakes this module's own sleeping dynamic bodies whose bounding spheres reach it with 5 cm to spare, never the thing that left it; a sleeper another owner made in the same world (debris) is that owner's to wake. Spheres are loose round a long thin box, so some bodies are woken that need not be; they fall asleep again.

## Tiers

**A body at LOD0 and LOD1, none past it** ([05 §5.11](../plan/05-simulation.md#511-integration-notes)). The system follows an entity at every tier and makes or removes its body as the tier hooks say:

- demoted past tier 1: the body is removed, and the entity keeps the transform the last read back gave it;
- promoted for the first time, with no body before: the body is made at the entity's transform and starts awake, as one materialized at tier 0 does, or asleep if its record says it rests (below);
- promoted back: a body is made at the entity's transform, asleep if it was asleep when it left;
- between tiers 0 and 1: nothing.

A kinematic body is made asleep on every one of these paths, at first sight too, and its first move wakes it: awake, it would wake what lies on it.

**A body's first promotion makes it, and it starts awake unless its record says it rests; every later change of its tier is not an event in the world: it wakes nothing and writes nothing back.** The first can wake a sleeper the new body touches and write its record as it settles, and where a tile materializes far and comes near it is every prop's first approach: write-back has no tolerance, so a pose a hair from the authored one replaces it in the document. A body never simulated has nothing that says it rests but its record, which may, and does once a world has seen it settle (below). After the first, what rests on a demoted body stays asleep where it is, and finds its support under it when that returns. A body that left asleep comes back asleep, its support there or not, so a tile of props crossing the edge of tier 1 writes none of them to the document. A deletion or an edit is an event wherever the things are: a support deleted or edited while it is away wakes the load lying where it was, and one deleted while the load is away brings the load back awake. A body also comes back awake when it was moving as it left, and when its record or its entity's transform was changed while it was away.

It never picks a tier. The tier an entity is materialized at counts once, when it is first seen: the driver passes its own configured tier on every edit, and an entity that has been promoted since keeps the tier it was given.

### A record that says its body rests

**`PhysicsProp.resting`, false by default (roadmap S148, written 2026-12-22, not yet compiled or run).** Without it a new body starts awake, because a crate authored in the air must fall. With it a dynamic body starts asleep at the record's place the first time it is made, whether it materializes near or far, so it is not read back and nothing is written: a village's crates stay to the bit where they were authored. A static or kinematic body does not read it.

- **It is about the first body only.** A body that was made is awake again after an edit of what it is made of or of where it lies, and comes back from a far tier as it left. So a prop moved by its record while a player is near is awake in its new place, and the pose it settles to replaces the authored one. An edit before the first body leaves one its author marked to start asleep, where the record now puts it; one the world marked starts awake there (`rest_place`, below). Saying it of a falling prop does not stop it. One whose entity something moved before it had a body starts awake.
- **It is asleep, not fixed.** A push, a contact with an awake body or its support's going wakes it, and it is then any other prop. A support deleted or edited wakes it wherever the two are, and whether either ever had a body: one with no body yet comes awake. Any neighbour within reach counts as a support, so an edit of one crate of a resting pile wakes those round it.
- **Nothing checks an author's mark: a prop marked resting in mid-air hangs there until something touches it**, and nothing of it is written while it does, in every world that loads it. That is how an author means it. Once touched it falls, and the world's mark replaces the author's; one that is to stay whatever touches it is `Static`. And a pile is still only if every prop in it says so: one that does not starts awake and wakes those it touches.

**From then on the world keeps the mark true** (roadmap S159, written 2026-12-22, not yet compiled or run): off when the body wakes, on when it falls asleep, saved with the place. So a prop that settled lies still after a load, or when its tile returns, and one that was falling when the game was saved or its tile was let go falls again from there.

- **It goes out as the place does**: `Body.resting` is a `@writeback` field, so what changed since the last flush is part of that flush's one transaction, attributed to `system` ([sim](sim.md#write-back)), and a crate's last place and its mark are never in two. A prop writes the mark when it changes state and not otherwise. One that woke and slept again between two flushes writes none, and neither does an unmarked prop that is awake from the start, since saying nothing already means that.
- **A prop whose record never carried the mark gains it when it first settles**: two values more in its record, the mark and its place. Without that a settled village would be awake again at every load.
- **With no body it says how the next one starts.** Away at a far tier it is as the body left. A load whose support is deleted or edited, or a prop whose own body was edited while it was away, is marked as moving although nothing moves yet, so a save made then loses nothing.
- **A load of props nobody moved writes nothing by itself.** A body made as its record says agrees with its record, so there is no change to flush, and the world's own write does not come back to it as an edit. An edit that contradicts a body there is, saying a sleeping crate moves or a falling one rests, changes no body and is answered once, at the next flush.
- **A write-back the document refuses is not said again until the state changes**: the entity store takes the bytes as its baseline when it reports them. So a prop whose "it moves" was refused still says it rests, and one saved then lies where the document last had it, unless the document has it somewhere other than where it rested.
- **An undo of the world's own write is an edit like any other.** With its place put back, the mark with it or not, the prop is awake there and falls again. With the mark alone put back nothing moves, and the next flush writes it again, which drops what could be redone.
- **The world's mark counts only where it was written** (roadmap S162, written 2026-12-22, not yet compiled or run). With `resting` the world writes `rest_place`, a fingerprint of the position and orientation the prop came to rest at, in the same transaction. A first body whose record names another place than it now has starts awake, so **a settled crate lifted, slid or turned in the document falls from there when a world next holds it, and whoever moves it edits its place and nothing else**. How the record came to change makes no difference: a command while no world runs or while the prop's tile is not loaded, an undo, a merge in which one side moved the crate and the other's world settled it, a layer file changed by hand. Moved back to exactly where it rested, it rests.
- **The record says `resting: true` until then.** An edit does not clear the mark, which stops counting: the next world to hold the prop writes the truth at its first flush, at a far tier too, where the prop has no body yet. A reader of records that wants to know whether a prop rests has to load it.
- **An author's mark names no place** (`rest_place` 0, the default) and holds wherever the record puts the prop when a world first holds it. To lay a prop the world has marked at rest somewhere new, set `rest_place` to 0 with its place **while no world holds it**: while one does, the edit of the place wakes the prop whatever `rest_place` says. A copy of a settled prop put somewhere else falls there, as a moved one does.
- **The fingerprint is the 32-bit FNV-1a of forty bytes**: the position's x, y and z as f64, then the orientation's x, y, z and w as f32, each lowest byte first, a negative zero taken as zero and a result of 0 written as 1. It is one small number a settled prop rather than seven, with 0 free to mean none. The numbers come back from a saved record to the bit, since JSON's are written in the shortest form that reads back the same. Two places share one by a chance of one in four thousand million, and a prop moved between those hangs. The function and the bytes it is taken over are part of what a record keeps: another of either would wake every settled prop once, so a case holds the value of one place.
- **Only the prop's own place is named.** A settled prop still says it rests where it was, and hangs there when it is next read, if while no world holds it the prop is made smaller, or its support is deleted, moved or made smaller. **Lift the lower of two settled crates and it falls from its new place, while the upper one hangs over nothing**: a first body wakes nobody at the place its record left, and the fingerprint cannot say where that was.
- **Two narrower ways lead to the same**: a support deleted and its load's tile let go before the next tick, which is when the load would have been woken; and a host that wakes a body between two ticks and lets its tile go before the next. engine-host does not do the second.
- **A static or kinematic prop's mark is left alone**: nothing reads it.

**Whether write-back should have a tolerance is not settled here.** It has none: `write_transform` skips only a transform equal to the last, the entity store's collection compares bits, and the flush commits every row. So a prop that says nothing still has its pose replaced by the one it settles to, up to the backend's 2 cm of allowed penetration away: once, since it then says it rests.

### What it does not do: hold a load whose support is away

**A load that is awake while its support is away falls through the place where it was.** The sequence: a crate sleeps on a table; the table is demoted to tier 2 and its body goes, the crate staying at tier 1, asleep at its place; something else wakes the crate, a thrown stone, a push, an edit of its record or of the table's; there is nothing under it, so it falls to the ground or, with no body there, for good, and write-back follows it into the document. A crate that had not yet fallen asleep when the table went falls at once. When the table returns the crate is where it fell, which can be inside the table: it lies there until something wakes it and is then pushed out. This stands until the tier assigner moves a support and what rests on it together (roadmap S146).

**A tile let go is not a deletion** (roadmap S147, written 2026-12-22, not yet compiled or run). The driver's hook says why an entity goes ([sim](sim.md#why-an-entity-goes)). `Unloaded`: the body is removed and nothing is woken, so a load in the next tile sleeps on, and one that is away itself comes back asleep. `Removed`, a record deleted or edited to a tile nobody simulates: what rested on it wakes and falls. An entity destroyed by something other than the driver counts as removed. **A support moved by an edit that no pass has read when its tile is let go counts as let go**: the world still had it in its old place, so its load sleeps on there, over nothing, as in the second case below; one deleted is looked for, and wakes it. What it leaves as it is:

- a load that is awake, or woken by something else, while its support's tile is not loaded falls, as it does when the support is away (above);
- **a support deleted or moved while its tile is not loaded reaches no hook**, since nothing holds it: its load sleeps where it was, over nothing, until something wakes it;
- a tile that comes back brings new bodies, each as its record says: what had settled is asleep, and what was moving, or was never simulated and says nothing, starts awake, wakes the sleepers it touches and is written where it settles. A static one does none of that.

### What a body loses

**Its velocity**, when it is demoted and when the world is saved. A crate that is falling when every observer leaves hangs where it was until one comes back, and falls from there, at rest. Neither the component nor the record has a field for it, so a run saved while something moves and loaded again is not the run left unbroken ([05 §5.10](../plan/05-simulation.md#510-determinism-and-replay)). A stack demoted and promoted while it sleeps comes back as it lay, and so does one saved and loaded.

## Refusals

A body that cannot be made is not made: the entity still exists with its components, `stats().refused` counts it for as long as it should have a body and has none, and each reason is logged once. `refusals()` lists them by record id, each with its reason, for a host's report.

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
- A dynamic body whose record says it rests, there or without naming a place, is first made asleep and is not written until something wakes it; one whose record says nothing, or that it rested somewhere else, is made awake.
- Once a dynamic body has been made, its record says after each flush that the document took whether it rests, and a world loaded from the record makes it so.
- A load writes nothing for a prop that lies still.
- After a body's first promotion a change of tier wakes no sleeping body and writes no transform.
- A tile let go wakes no sleeping body and writes no transform; a record deleted or moved while a world holds it wakes what rested on it.
- The same records end on the same bytes at one worker and at four, and in whatever order they were inserted into the document.
- A body never outlives its entity or its `Body` component, whatever removed them, nor the system.
- After the last record is deleted the physics world holds none of this module's bodies or shapes.

**Public API.** `include/systems/bodies/bodies.h`: `BodySystem` (`install`, `hooks`, `stats`, `refusals`, `entity_of`, `body_of`), `BodyStats`, `Refusal`, `RefusedEntity`, `check_body`, `k_determinism`, `k_body_tiers` and the size and mass ranges. Types from `schemas/bodies.schema`: `Body` (component), `PhysicsProp` (record) and its mapping, `BodyShape`, `BodyMotion`.

**Depends on.** `base`, `containers`, `math`, `log`, `ids`, `sim`, `ecs`, `physics`, `schema`, `schemas`, `bodies_schemas`.

**Testing.** `tools/dev.ps1 test -Filter bodies`; no case opens a device. Each invariant above has a case, and so have a box dropped on another and its record's position, a kinematic entity pushing a box, a demotion and a promotion, an edit of the shape, of the name and of the place, the refusals, a contact naming its two entities, a crate falling when its table is deleted, near or while either is away, a crate that stays asleep when its table's tile is let go and returns beside one that falls when that table is deleted, deleted with its tile or moved to another, a prop that says it rests beside one that does not, its support deleted with either made or not, one edited before it ever had a body, and the edits that do and do not wake it, the mark the world keeps (a prop that settled still in the next world with nothing written, one caught falling falling again there and across its tile's going, a mark that contradicts its body answered once, an edit that brings back no stale mark, a support deleted far from everyone, a prop edited, moved or woken as it was away, a settled prop lifted while no world holds it, near, far and in a tile let go, one turned, an author's mark moved with its record, the fingerprint of one place, the mark and its place in one transaction, a merge of a side that moved a crate and one that settled it, a settled heap read back from its text, and two runs marking the same props at the same flushes), the step under a narrowed tier mask, a heap that falls the same after 300 empty steps, and the refused listed with their reasons. Through the protocol: `apps/engine_cli/tests/world_bodies_tests.cpp` (`-Filter engine_cli`), a crate dropped, rested and read back from its record, the steps against the ticks, a refused prop named and mended, a run in one call against the same run in two, a session with no body and then its first, a box in a fresh session against one in a session 300 ticks old, a settled crate and a falling one each read by a second host, and a settled one lifted before that host's first run. Benchmarks: `tools/dev.ps1 bench -Preset msvc-release -Filter 'bodies.*'`.

**Performance notes.** `bodies.tick_resting`, `bodies.tick_one_awake` and `bodies.tick_falling` tick the whole scheduler over 100, 1,000 and 10,000 boxes: all asleep, all but one asleep, all awake; not measured yet. Waking is the product of the bodies that went and the sleepers left, so removing a thousand from among a thousand is a million distance checks, once.

**Not yet.** engine-host alone installs it, and with no ground but the records'. A support and its load changing tier together (S146), a support deleted while its tile is not loaded that still wakes its load, a tolerance in write-back. The velocity a body had; a wake that asks the backend's broad phase instead of measuring; a list of active bodies from the physics module, for a world where a few of many are awake.

## Capability contract (ADR-0027)

This is a capability: it was added without editing `core/`, `foundation/`, the render graph, the scheduler, or another capability, and it can be removed from the build the same way.

| Registration point | This capability | Status |
|---|---|---|
| Capabilities it requires | `engine_capability_requires(bodies ecs physics)` | declared; off when either is off |
| Component and record types | `systems/bodies/schemas/bodies.schema`: `Body`, `PhysicsProp` and its `materialize` declaration | written |
| Tick scheduler entry | `bodies.push`, `bodies.step`, `bodies.read_back`, in the scheduler's table | written |
| Render-graph passes | none: whoever draws reads the transforms | not needed |
| Content-build derived step | none | not needed |
| Protocol methods | none of its own: its records reach the world through materialization, and `session.run_headless` reports `bodies` | written |
| Tunables | none: what a body is like is its component's | not needed |
| LOD policy | tiers 0 and 1 (above) | decided |
| Determinism | `bodies::k_determinism` = `hashed` | cases written |
| Zero cost when unused | no linked code (`ENGINE_WITH_BODIES=OFF`); installed with no `Body`, no slot and the backend's step of an empty world, which engine-host spares a session by installing it with the first body | written |
| Tests and size table | `tests/bodies_tests.cpp`, `tests/size_table.cpp` (`Body` 40, a slot 112) | written |
| Bench | `bench/bodies_bench.cpp` | written |
| Removal proof | `ENGINE_WITH_BODIES`, off in the minimal build and without the ECS or physics | not built yet |

**Removing it.** `cmake --preset msvc-minimal` (or `-DENGINE_WITH_BODIES=OFF`, or `msvc-no-ecs`) drops the module, its tests, its bench and its schema library; the module disappears from `build/<preset>/modules.json` and is listed there under `disabled_capabilities`. Everything else still builds and passes.
