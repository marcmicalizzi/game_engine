# support (domain)

**Purpose.** A support graph answers one question: when this element is damaged, what is no
longer held up? The module owns the graph of one object (its elements and the load paths between
them), the state of one instance of that object (which elements stand, what each carries, the
capacity each path has left), the defaults of [ADR-0020](../adr/0020-physically-reactive-world-by-default.md)
(destruction on per material category, an `Indestructible` flag, an override per category, a
global switch) and the damage query. It is roadmap S46's first stage and plan
[05 §5.8](../plan/05-simulation.md#58-destruction)'s "support graph". It moves nothing, draws
nothing and saves nothing: a query's answer is a list of unsupported groups in id order, for the
pre-fracture build and the collapse (S47, S48) to turn into bodies.

**It is not a structural analysis.** There is no moment, no stiffness, no buckling, no
deflection and no dynamics. A load divides evenly over the supports that bear it, whatever their
stiffness or position, and a path breaks when its share exceeds a capacity that is one integer.
A real beam on three posts does not load them by thirds. What the rule buys is an answer that is
the same on every machine, costs what the damage reaches, and is right about the things a player
sees: a thing with nothing under it falls, and a thing left on too little brings that down too.

**Why this shape.**

- *Integers, and a state that is hashed.* Damage and collapse are events in the log and the sim
  hash (plan [05 §5.15](../plan/05-simulation.md#515-capability-inventory), "Structural load"),
  so the same damages must end in the same state on MSVC, GCC and Clang at either CPU baseline.
  Masses are whole kilograms and loads and capacities whole newtons; a division's remainder goes
  to named paths, so no newton is lost or made; nothing is a float.
- *Two objects, not one.* `Graph` is what the object is: immutable, built once, the same for
  every instance of a building, and derived data when the content build makes it. `State` is one
  instance: 16 bytes an element and 4 a path that are hashed, and scratch beside them that is
  not. A settlement of one house design holds one graph.
- *Flat arrays.* Nodes sorted by id, edges sorted by (from, to) with an offset per node, and the
  edge indices again sorted by (to, from): compressed adjacency both ways in three arrays, no
  pointer and no per-node allocation. An element's index is its id's rank, so everything returned
  in index order is in id order with no sort.
- *The description says what holds what.* The module never guesses a graph from a mesh
  (plan [14 §14.8](../plan/14-structures.md#148-destruction-and-interaction-later)): it is handed
  elements and paths. This stage's input is the tagged elements themselves; deriving them from a
  building's description is the next stage, and needs the description to name posts and beams,
  which it does not yet.
- *Nothing in it says "structure".* Nodes are elements and edges are paths with a capacity, so
  the network graphs of plan 05 §5.15 (S51) can start from the same type. Nothing was generalised
  for them.

**Owned data.** `Graph`: `Node` (24 bytes: id, mass, two offsets, ring, flags) and `Edge`
(12 bytes: from, to, capacity), plus a `u32` per edge for the dependents' list. `State`:
`ElementState` (16 bytes: load, depth, status) per element and the capacity left per path. The
schema types `engine.support.Category`, `Element` (the tag) and `Settings` (the switches) in
`domain/support/schemas/support.schema`.

## The rule

The state is a function of what stands and what capacity each path has left:

1. **Depth.** An element's depth is the fewest live paths from it to the ground: 0 for a
   grounded element, one more than its nearest support's otherwise. A path is live while it has
   capacity left and both its ends stand. An element with no depth is unsupported, and falls.
2. **Bearing.** A support *bears* an element when the path between them is live and the support
   is in another ring, or in the same ring and strictly nearer the ground. A **ring** is a set of
   elements that, as built, each rest on every other through some chain of paths (a strongly
   connected component; almost always one element alone). Without the second clause two
   elements leaning on each other would pass a load round for ever.
3. **Load.** An element carries its own weight (its mass times 9.80665 N/kg, to the nearest
   newton) and every share dealt to it. It deals that load evenly over the supports that bear it;
   when the division leaves a remainder, the first supports in id order take one newton more.
   A grounded element deals nothing: what reaches it has reached the ground.
4. **Breaking.** A path whose share exceeds its capacity breaks: its capacity becomes 0, for
   good. Every such path breaks **at once**, then depths and loads are found again, and so on
   until a round breaks nothing. Breaking at once is what makes the outcome independent of the
   order paths are looked at in.

Rings are found once, at the build, and are not refound as elements go: two elements that held
each other as built are still judged by nearness to the ground after one of the paths between
them has gone. That keeps the rule a function of the graph and the state alone, and it only
decides which of two mutual supports carries the other.

A **group** is what fell in one query and still hangs together: fallen elements joined by paths
with capacity left. A path that broke joins nothing, and a destroyed element is in no group (it
is gone, not fallen). Elements within a group are in id order and groups are in the order of
their smallest id.

## The query

`State::reset` is the one pass over a whole graph: it finds every depth and load, and settles, so
an object that cannot carry itself as built breaks and drops what it must there and reports it
(`as_built`, empty for a sound object; the content build can treat a non-empty one as a verdict
on the description). Every later query is local, and relies on the state being settled:

1. **Upward.** Only elements that rest, through live paths, on something that went can have a
   new depth. That set is walked from the damage; a support outside it kept its depth and seeds
   the search, and the set's depths are relaxed nearest first. Whatever ends with none falls.
2. **Downward.** Only that set, what it rested on, and everything below either through bearing
   paths can have a new load. Those loads are dealt again from the top (a higher ring first, then
   the deeper element). An element just outside the set that bears on a member is read for the
   share it still deals, and its other supports are looked at to know how many divide its load;
   nothing beyond them is.
3. **Again.** Shares that changed are tested; the paths that break are the next round's damage.
   Every round but the last breaks at least one path, so a query ends after at most one round
   more than the object has paths. Nothing else caps it: a collapse that goes link by link
   through a large object is resolved in the one call.

So a query in one house reads none of its neighbour's elements, in the same graph or another,
and its cost is what the damage can affect, never the settlement: `Report::visits` counts every
time the query came to an element, `State::visited` says whether the last query came to a given
one, and the tests hold both. (The look at an element's supports to count its bearers is one path
down from an element that was counted, and is not counted itself.) There is no per-tick work.
**That holds for houses that share no element.** Where the
load of an element is dealt again, everything that rests on it is read for its share, so two
houses on one footing or one party wall read each other's bearings there, and one ground element
under a whole settlement would make every query read all that stands on it: give each house its
own.

`destroy` removes an element (or several in the same instant); `weaken` takes a number of
newtons from every live path the element rests on or bears, which is how damage short of
destruction reduces capacity (plan 05 §5.8).

**Where the order of damages matters, and where it does not.** If no path breaks along either
order, the final state is a function of the set of damages alone: the elements destroyed are the
same, and depths, loads and falls follow from them. The tests destroy five elements forward,
backward and at once and compare hashes. **When a path breaks, order matters, and is meant to:**
a post knocked out while the beam is loaded overloads the other post and brings beam and load
down, while the same post knocked out after the load was removed leaves the beam standing. The
log replays damages in tick order, so the order is part of the input. Several elements in one
`destroy` call go in the same instant, before any share is dealt, which is the answer for
damages of one tick that should not depend on their order within it.

## The defaults

A category is destructible by default when a strength is recorded for it; today that
is the two timber categories, from EN 338:2016 (softwood C16, hardwood D30), **taken from a
transcription, to be checked against the standard** (EN 338:2016 itself not read).
**`SOURCE-OWED`**: the transcribing library's licence is still to be read on its host's own page,
and then the figures from it; until then the timber figures are stated choices and pin nothing.
A category records
three figures, each under its property's name: compression **perpendicular** to the grain (2.2
and 5.3 N/mm^2), which is what `bearing_capacity_n` multiplies by a bearing's area; bending
strength (16 and 30 N/mm^2), unused yet; and **mean** density (370 and 640 kg/m^3). The two
strengths are characteristic values, the 5th percentile and not an average. **None of them is a
post's strength along its grain**: that is compression parallel to the grain, 17 and 24 N/mm^2,
which no default records because nothing in this stage computes a member's own capacity.
[The grounding page](../experiments/support-strengths.md) has the sources, what was and was not
read, and why the figures are characteristic strengths and not design values. **Brick, rubble
stone, thatch and tile have no figure yet and are off by default**: ADR-0020 turns destruction on
for a category that "defines strength", and an invented one would be worse than none.
`Settings::force_on` switches such a category on for a caller that supplies its own capacities;
`force_off` switches any category off and wins; `enabled` is the global switch.

What "off" means, at the three sizes:

- **The object.** The global switch off, the object `Indestructible`, every element
  `Indestructible`, or every element's category off: `Graph::build` says which and leaves the
  graph empty. An empty graph holds zero bytes, a state reset with it holds zero bytes, and a
  damage returns `no_graph` having read nothing.
- **One element.** An element that is `Indestructible` or whose category is off, in an object
  that has destructible elements, stays as a node that cannot be damaged and holds what rests on
  it as the ground does: a timber roof on brick walls is a graph whose walls are ground. What the
  description says such an element rests on is not read.
- **No tag.** An element without the `Element` tag is in no graph.

## LOD policy

The query is the same at every tier (`k_lod_tiers` is all four): it is a local walk on damage
with no per-tick work, the state is hashed, and a hashed state may not depend on where an
observer stands (ADR-0010). What a tier changes is what the consumer does with the groups, bodies
at LOD0 and LOD1 and a variant swap with persisted state beyond (plan 05 §5.15, "Destruction and
fracture"); that policy and its hysteresis belong to the collapse (S48), which has an observer
score to apply them to. This module has none.

## Determinism

`hashed` (`k_determinism`). The graph does not depend on the order it was described in; the
state is integers; a query's outcome does not depend on the order memory was visited in, since
paths break a round at a time and shares go by id order; `State::hash` covers the graph, every
element's state and every path's capacity and is pinned over a seeded frame on Clang and GCC; the
same number from MSVC is owed. Byte order is little-endian on every supported platform, as
`core/hash` assumes. The module starts no thread, so no answer depends on how many there are: a
built `Graph` is only read, and any number of threads may query their own `State`s against it,
but one `State` is one thread's at a time.

**Invariants.** Each is a case in `tests/support_tests.cpp` or `tests/reference_tests.cpp`.

- A post under a beam: with the post gone the beam is reported; with a second post it is not.
- A chain where the extra load breaks a second support is resolved in one query, in three
  rounds, with the broken paths and the group in a fixed order.
- Groups come in the order of their smallest id, and elements in id order within one.
- Elements holding only each other are unsupported: a ring on a post when the post goes, and a
  ring on nothing as built.
- Damage in one house reads none of its neighbour's elements, and reads the same number of
  elements in a settlement of 4 houses as in one of 64.
- `Indestructible` (the object's flag and every element's), a category off (by default and by
  override) and the global switch each give no graph: zero bytes, zero visits.
- An element that cannot fail holds what rests on it as the ground does, and refuses damage.
- The same damages in another order, and at once, end in the same state when no path breaks;
  the case where a break makes the order matter is pinned as differing.
- Malformed input is refused and leaves no graph: an edge to nothing, a capacity below zero or
  past 2^32 - 1, no grounded element, two elements with one id, a path to itself, the same path
  twice, a grounded element resting on another. A path of capacity 0 is not malformed: it holds
  nothing. (More elements or paths than a 32-bit index names are refused too, `too_many`; no case
  reaches that, since it takes some 64 GiB of input.)
- The weight that reaches the ground is the weight of what stands (no newton lost or made).
- After every query the state equals a linear recomputation (`State::check`).
- The local query is the rule: on 500 seeded random objects with rings, tight paths and
  unsound-as-built cases, damage after damage, it ends in the same statuses, depths, loads and
  capacities as the rule evaluated over the whole graph each round, with the same rounds, groups
  and broken paths.
- A pinned hash over a seeded frame, the same on Clang and GCC.
- The default strengths are the stated choices, held as the constants' own values.

**Public API.** `include/domain/support/support.h`: `Graph::build` from an `ObjectDesc` and
`Settings`; `State::reset`, `destroy`, `weaken`, `hash`, `check`; `Report`; `strength_of`,
`category_on`, `bearing_capacity_n`, `weight_n`.

**Depends on.** `base`, `containers`, `hash`, `support_schemas`.

**Testing.** `tools/dev.ps1 test -Filter support`; no test needs a GPU. Benchmarks:
`tools/dev.ps1 bench -Filter 'support.*'`.

**Performance notes.** The budget: a query's cost may grow with what the damage reaches and not
with the settlement. `support.damage` destroys both posts under one plate of a
14-element timber frame in a graph of N frames (the plate falls, the roof holds), a different
frame each iteration; `support.probe` runs a query that changes nothing from one rafter.
`linux-gcc-release`, x86-64-v3, 2026-12-21, on a shared 4-core container:

| Houses in the graph | `support.damage` | `support.probe` | `support.build`, per element | `support.reset`, per element |
|---|---|---|---|---|
| 1 | 1.27 us | 0.74 us | 135 ns | 68 ns |
| 64 | 1.25 us | 0.57 us | 243 ns | 84 ns |
| 4096 | 1.44 us | 0.55 us | 310 ns | 211 ns |

Machine state: the harness's WARNING was raised, "other processes used 100.0% of the CPU and the
GPU was 0% busy; these numbers are upper bounds" (other builds were running), so the figures
are upper bounds; the ratio down a column, taken in one run, is what the table is for. Nothing
has been measured on Windows or on a quiet machine.
The query is flat from 1 house to 4096 (57,344 elements), the last step being the cache, since
each iteration lands in another house. The build and the reset are the two passes that are
allowed to be linear. Memory: 24 bytes an element and 16 a path for the graph; 16 and 4 for the
hashed state, and 24 an element of scratch marks beside the query's lists, which grow to what a
query pushed and are reused. A query that pushes no more than an earlier one therefore has
nothing to allocate; no case counts it yet. The scratch is each instance's own, and `reset` leaves
its lists at the whole object's size, so it outweighs the hashed state: many instances at once
would want to share it.

**Not yet.**

- The graph of a building from its description (the next stage of S46): the description has
  storeys, walls, openings, stairs, roofs and chimneys and no posts, beams or joists.
- Strengths for brick, rubble stone, thatch and tile, and joist spans, each read from its source
  ([the grounding page](../experiments/support-strengths.md) lists what to read). The bending
  figures are recorded and nothing uses them yet: a member's capacity from its section and span
  is the next stage's.
- The timber values' source (`SOURCE-OWED`): the transcribing library's licence read on its host's
  own page, then the figures read from it. After that, the values checked against the standard
  itself: they are taken from a transcription (EN 338:2016 not read).
- The graph as derived data in the content build, the state in a save, and the events: S47 to
  S49. The `Element` component is declared and nothing materializes it yet.
- A category is this module's own enum until the engine has material categories.

## Capability contract (ADR-0027)

This is a capability: it was added without editing `core/`, `foundation/`, the render graph,
the scheduler, or another capability, and it can be removed from the build the same way.

| Registration point | This capability | Status |
|---|---|---|
| Capabilities it requires | none | this capability stands alone |
| Component and settings types | `domain/support/schemas/support.schema`: `Category`, `Element`, `Settings` | built |
| Tick scheduler entry | none | not needed: nothing ticks; a query runs when a damage arrives, and the collapse (S48) owns the system that calls it |
| Render-graph passes | none | not needed: the module draws nothing |
| Content-build derived step | none yet | the next stage's: a building's graph from its description |
| Protocol methods | none | not needed |
| Tunables | none | ADR-0020's switches arrive in `Settings`, filled by whoever owns one; the module reads no global |
| LOD policy | `k_lod_tiers`: every tier, the same query | built; the consumer's tiering is S48's |
| Determinism | `support::k_determinism` = `hashed` | built; pinned on Clang and GCC |
| Zero cost when unused | no instances (plan 11 §11.10): an object that is off has an empty graph and state, zero bytes and zero visits, and an untagged element is in no graph | built, tested |
| Tests and size table | `tests/support_tests.cpp`, `tests/reference_tests.cpp`, `tests/size_table.cpp` | built |
| Bench | `domain/support/bench/support_bench.cpp` | built |
| Removal proof | `ENGINE_WITH_SUPPORT`, off in the minimal build | works: `linux-clang-minimal` configures without it and lists it under `disabled_capabilities` |

**Removing it.** `cmake --preset msvc-minimal` (or `-DENGINE_WITH_SUPPORT=OFF`) drops the
module, its tests, and its bench; the module disappears from `build/<preset>/modules.json` and
is listed there under `disabled_capabilities`. Everything else must still build and pass.
