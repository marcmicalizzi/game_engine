# placement_check

Layer: domain. Status (2026-12-27): the library is built, with the search for neighbours that took the place of its first (G319), and its cases pass with MSVC and Clang in debug builds and GCC in a release build, the search's pinned counts the same on all three; its bench has run in a release build (roadmap G19, and the first of A17's validators; [plan 07 §7.4](../plan/07-content-pipeline.md#74-validation-rules-automatic), [plan 06 §6.6](../plan/06-agent-tooling.md#66-introspection)). Nothing calls it yet: the reader that makes boxes of a scene's placements is the next piece of work, and the protocol method comes later ([below](#not-yet)).

## Purpose

Say which placed things float, are buried, stand in one another, or cannot be walked to, before anybody has to notice it in a picture. A generator, a village's plan and an agent's edit all place things by rules of their own, and each rule can be right and the result wrong: a crate left in the air when the shelf under it was moved, a hut on the far side of a river nobody can cross.

It is a pure function: boxes, a ground and perhaps a navigation mesh in, a sorted report out. It reads no scene and no document, so the same check serves the content build, the protocol and a generator's own tests.

**What it is handed is boxes, not meshes, and every finding is a warning.** An arch's box holds everything that stands under the arch; a tree's box reaches down as far as its lowest twig, and is full where the tree is air. A finding says *look here*; it never says a build is refused. A caller silences what it knows to be right with a box's flags.

## Owned data

None. `check` allocates while it runs and hands back a `CheckReport`; nothing is kept between calls.

## The rules

| Rule | Found when | `distance_m` | `at` |
|---|---|---|---|
| `placement.floating` | every sample of its underside is more than `float_m` over the ground, and it rests on nothing that stands | the least gap | the sample with that gap |
| `placement.buried` | its top is under the lowest ground sampled beneath it | how far under | over its middle, at its top |
| `placement.interpenetrating` | two boxes overlap by more than `overlap_m` along **every** separating axis | the least overlap: how far one must move to leave the other | the middle of the overlap of their upright bounds |
| `placement.unreachable` | it needs access, and no walkable point is within `access_m`, or none of those near it is joined to the start | to the nearest walkable point (`not_connected`), or `access_m` itself (`no_walkable_point`: farther than this) | that point, or the middle of its underside (`no_walker_width` is of no box: a null id, and 0 for both) |
| `placement.invalid_box` | a number is not finite, the box is empty, the rotation is zero, or a corner is outside the world | 0 | its position, or zero where that may not be a number |

`Finding::detail` says which way a rule with more than one was broken: `no_walkable_point`, `not_connected` or, where no box could be asked, `no_walker_width`; and for an invalid box `not_finite`, `empty_box`, `no_rotation` or `outside_world`. **The rules' names and the details' are published**: one may be added and none changes. They have the form of the content build's rules, a subject, a dot and what is wrong with it. An invalid box is in no other rule: one bad record costs one finding, not a finding with every neighbour.

**The tolerances are choices**, 0.05 m, 0.05 m and 2 m, and no source is claimed for them: five centimetres is about what a base sunk a little into rough ground hides, and two metres about an arm and a step. They are fields of `CheckConfig`; one that is not a finite number of zero or more is replaced by its default, and the report carries what was used.

**Floating asks the gap at each sample, not the lowest corner against the highest ground.** For a level box they are one number. For a slab laid along a slope they are not: its lowest corner is far under the ground's highest point while its whole underside may hang a metre in the air.

**The ground is asked no more than a metre apart, and 81 times a box at the most**: the corners and the middle always, a grid between them, and past 8 m by 8 m a coarser one that takes its points from the finer side, so a long wall keeps its points along its length. What lies between two samples is not seen — a pit under a box that stands, or a ridge narrower than the step that holds a box said to float — and the tests hold that as a limit. A height that is not finite is no ground: a box with no ground under any sample is counted (`without_ground`) and neither rule is said of it.

**A box rests on another** when its lowest point is within `float_m` of the other's highest, the other begins lower, and their outlines overlap seen from above by more than a millimetre. Whether the other *stands* — on the ground, on something that stands, or because it may float — is settled from the lowest box up in one pass, which is enough for a stack of any height because a holder always begins below what it holds. So a stack is quiet, and when its lowest box is taken away every box over it is found.

**Access is asked along the outline of the underside**, not from the middle: the ground under a hut is not walkable, and the middle of a hut six metres across is farther from the path than its door is. The points stand a step apart along each of the four sides, one a side at the least: a side is asked once, and once more for each whole step in its length, 84 times for a wall of 100 m at 1.2 m. A row of points is centred on its side, so what is left past the whole steps is shared by the two ends, less than half a step each, and each point is worked out from its index and not from the one before. Ground that only the inside of the outline is near is not seen. Where the underside is sunk, the question is asked from the ground. A `CheckNav::start` that is not on the mesh makes everything unreachable, which is the caller's mistake to see.

**The step is the walker's width**, `CheckNav::walker_width_m`, which whoever fills the table takes from the parameters the mesh was built with: twice its walker's radius. `CheckConfig::access_step_m` is zero by default, and zero means that width; so does a step that is negative, not finite or under a centimetre. Any other step is used as it is, and `CheckReport::used` carries the step asked at. A step over twice `access_m` leaves stretches of a wall between two points that neither reaches. There is no width to fall back on, because the check knows of no walker but the one it is told of: when a box needs access, no step is named and the width is zero, negative, not finite or under a centimetre, no box is asked, and the report has **one** `placement.unreachable` finding of detail `no_walker_width`, of no box, for the whole table. `CheckReport::access_unasked` counts the boxes that needed access and were not judged, for a caller that goes by a finding's box and would pass that one over. The other rules are unaffected.

**One box is asked from no more than `max_access_points` points**, 4,096 by default. A footprint a kilometre square is ⌊1000 / 1.2⌋ + 1 = 834 points a side and 3,336 in all; the next power of two holds a square of up to 1,228 m (1,024 a side), which is past any one thing a world places, and is reached by a record whose scale is wrong. Without the bound such a record, a thousand kilometres a side, is 3.3 million questions to the mesh. Past it **the step is widened to fit**: of the points allowed, one a side is kept, and what is left is shared between the long sides and the short by their length, so a step is (long + short) / ⌊(`max_access_points` − 4) / 2⌋. A bound under four counts as four. The widening is counted (`CheckReport::access_widened`, the boxes that were reached with the ones that were not), and a finding of such a box has `step_widened` set. It changes what the answer means one way only: a box that was reached is reached, but **a wider step can miss a gap narrower than it**, so a finding with `step_widened` says that no way was found at that step, not that there is none.

## Invariants

- **The report does not depend on the order the boxes came in**, byte for byte: findings are sorted by rule, id and other id, a pair is worked out with the smaller id first, and a finding's spare bytes are named and zero.
- **Nor on where the world is**: all of it is in f64, and 420 km from the origin the distances are the same to a millimetre. The ground is asked in whole millimetres, as a scene's ground is.
- **The exact test is run on every pair of boxes whose upright bounds meet, once, and on no other**, bounds within `float_m` of each other up and down counted as meeting; bounds that touch meet. What finds the pairs decides what a check costs and never what it says ([below](#the-search-for-neighbours)).
- **It runs on the caller's thread**, so there is no thread count for a report to depend on. The search orders by the standard library's `nth_element` and `partition`, whose order among equals differs between toolchains; the sets it cuts, the two counts and the sorted findings do not depend on that order.
- **A rule keeps its first `max_per_rule` findings and counts the rest** (`found`, `omitted`): what is left out is what sorts last, never what came last.
- A pair is one finding, `id` the smaller of the two.
- No trigonometry: a rotation is a quaternion, and it need not be of unit length.

## The search for neighbours

`src/neighbours.h` (roadmap G319, in place of G19's sort along one axis). **It is a tree of the boxes that is walked while it is built and never kept**, because a check asks it once: there is nothing to rebuild and nothing to look up later.

- **Cut.** The bounds are halved at the median of where they begin, along the axis on which they begin the furthest apart for the longest of them. Sixteen or fewer are compared each with each. A median and not a middle, so that a crowd is cut as finely as a scatter is and one box a thousand kilometres up takes one cut.
- **Match.** Across a cut, the boxes that reach over it are matched with those they reach, one axis after another. A box that holds every beginning left on the other side is done with that axis; any other goes on down the halves. Two intervals meet when one begins within the other, so each pair is met one way and once.

**Why not a grid, or a tree that is kept.** A grid needs a cell, and the boxes have no size in common: a crate, a wall of a hundred metres and a record scaled a million times too large. Beams side by side fill one cell of any grid as coarse as they are long. A tree of bounding boxes is as good as its boxes are small, and a node that holds one long beam of each direction of a floor is as large as the floor. Both do well on what a generator places and can be quadratic on what an agent may write, which is whom this is for.

**The bound**: for N boxes of which K pairs of bounds meet, no more than a constant of N (log N)⁴ + K, whatever the shape: a logarithm for the cuts and one for each axis of a match. That is by reasoning, and is the most; where few boxes reach over a cut, as in a scatter, it is N log N. It is strict of the pairs compared and holds of the time on average: the median is the standard library's `nth_element`, which is linear on average and not promised to be always. The three shapes the sort compared every pair of or near it, long beams side by side, more than a quarter of the boxes in one tall column, and a crowd with the rest strung out along one axis, are cases and bench rows; so are thin beams along all three axes woven through one another, where a third of the boxes reach over the first cut along any axis and a match has to go on to its second axis and its third.

**What is not bounded is K, which is of upright bounds and not of boxes.** A heap whose boxes do stand in one another is that many findings. But beams side by side and turned 45° have upright bounds that all meet though no two touch, and each of those pairs is tested exactly: N(N−1)/2 of them. `pairs_tested` is that K, and `pairs_swept` the pairs the search brought together to find it. That one may count a pair twice, since past a match's first axis a pair is asked both ways round; it is handed over, and tested, once.

## Public API

`domain/placement_check/placement_check.h`: `check(boxes, config, ground, nav)` and its types `PlacedBox`, `CheckConfig`, `CheckGround`, `CheckNav`, `Finding` and `CheckReport`; `rule_name` and `detail_name` for a diagnostic.

- **Flags**: `k_may_float` (a lamp on a wire, a bird), which also lets the box hold up what is on it; `k_may_overlap` (an arch, a tree's crown), which silences a pair when either of the two has it; `k_needs_access`, without which access is not asked. Something meant to be under the ground has no flag: leave it out.
- **The ground** is `scene_gen::HeightFn`'s type, spelled again here so that the module needs no scene; a test holds the two equal. No function is flat ground at 0, as `scene_gen::Ground` has it.
- **The navigation mesh** is two functions and a context, where a walker starts, and how wide the walker is.

### Behind the table: the navigation mesh

[nav](nav.md) is a capability, and a module that is not one may not depend on it ([ADR-0027](../adr/0027-additive-capabilities.md)), so the caller writes the two functions, and fills `walker_width_m` with twice the `NavBuildParams::agent_radius` it built the mesh with. `tests/nav_access_tests.cpp` has them: `nearest` is `NavMesh::find_nearest` with the distance as its half extents, `connected` is `RegionGraph::connected`, and both move a world position into the mesh's own frame first, since the mesh is float32. `connected` is as coarse as the region graph is: two floors of one tile that nothing joins can be told apart only where their regions' bounds are.

## Depends on

base, containers, math, ids. Its tests link [scene_gen](scene_gen.md) for the type's one assertion, and nav where the configuration has it.

## Testing

`placement_check_tests.cpp` has a case a rule, each small enough to work out by hand, and the limits stated above held as limits. Two of its scenes are there to make a shorter check fail: planks turned 45° whose upright bounds overlap by 2.5 m, and two cubes edge to edge that only the cross of their edges parts. `neighbours_tests.cpp` holds the search to the sort it took the place of, kept in `tests/axis_sweep.h`, and to the rule asked of each with each: the same pairs, each once, over ten kinds of generated placement (`tests/neighbour_scenes.h`) at four seeds, and a cost that grows as the boxes do where none meet. One of the ten is a weave of long beams that do meet, 12,288 pairs among 768 of them worked out by hand, which a search that lost crossing pairs would fail. The search's counts over a grid, a line, beams and a box gone wrong are pinned exactly in `placement_check_tests.cpp`: they are a function of the boxes, of `k_few_bounds` and of where the search cuts, so a change of any of the three moves them and nothing else may. `nav_access_tests.cpp` asks the engine's own mesh, 420 km out. No case opens a GPU device.

```powershell
tools/dev.ps1 test -Filter placement_check
```

## Performance notes

The bench is over flat ground, in two parts.

- **A whole check**: `placement_check.square_scatter`, `.beams`, `.tall_column`, `.crowd` and `.woven_beams` at 10,000 and 100,000, with no navigation mesh. `placement_check.square_scatter_one_misscaled/100000` has one box whose footprint is a million times too large and which needs access, over a mesh that has nothing near it: a row of its own, so that the difference from the plain one is the one box's, a pair with each of the others and at most 4,096 points. `placement_check.square_scatter_one_misscaled_all_axes/100000` has that box too large in height as well, and should cost the same.
- **The search alone against the sort**: `placement_check.search.<scene>` and `placement_check.sweep.<scene>`, the scatter at 10,000, 100,000 and 470,000, about what a forest's staging holds, and the other shapes at 1,000, 4,000 and 16,000, where the sort is still short enough to time.

**Measured on 2026-12-26, as upper bounds**: `msvc-release`, one thread of an i9-10980XE, with other processes at 19% to 20% of the CPU and a test on the graphics card beside it. Medians, in milliseconds; both searches' times hold the copy of the bounds each is given.

| Boxes | Search | Sort | Sort / search |
|---|---|---|---|
| scatter, 10,000 | 3.16 | 2.90 | 0.92 |
| scatter, 100,000 | 45.0 | 73.3 | 1.6 |
| scatter, 470,000 | 251 | 672 | 2.7 |
| beams, 1,000 | 0.106 | 1.38 | 13 |
| beams, 4,000 | 0.577 | 21.5 | 37 |
| beams, 16,000 | 2.70 | 342 | 127 |
| tall column, 1,000 | 0.180 | 0.448 | 2.5 |
| tall column, 4,000 | 0.928 | 6.63 | 7.1 |
| tall column, 16,000 | 4.43 | 103 | 23 |
| crowd, 1,000 | 0.194 | 0.309 | 1.6 |
| crowd, 4,000 | 0.994 | 3.92 | 3.9 |
| crowd, 16,000 | 4.70 | 56.2 | 12 |
| woven beams, 1,000 | 0.377 | 1.49 | 3.9 |
| woven beams, 4,000 | 1.83 | 20.8 | 11 |
| woven beams, 16,000 | 8.93 | 312 | 35 |

| Whole check | 10,000 | 100,000 |
|---|---|---|
| scatter | 5.02 | 59.6 |
| beams | 11.9 | 124 |
| tall column | 4.48 | 55.5 |
| crowd | 4.73 | 54.7 |
| woven beams | 12.4 | 146 |
| scatter, one box too large in its footprint | | 103 |
| scatter, one box too large on every axis | | 103 |

The sort is the faster on the scatter of 10,000 alone, by 8%, and the two cross between that and 100,000. The search is the check's only path all the same, and the sort is the tests' and the bench's reference. `k_few_bounds`, 16, is a choice among near equals: the same rows at 8 and at 32 were within a fifth of these either way, and at 64 as much as 38% slower (woven beams) and nowhere more than 6% faster. All of these runs had other loads beside them, so a difference of a few percent says nothing, and the sort's 8% is one of those.

By count: a box costs 5 to 81 ground queries, which is where the time will be over a ground that is not a table. The search holds one list of 56 bytes a box, 26 MB for 470,000, and allocates nothing else. The sort compared about √N/2 pairs a box on a square scatter, 495,000 for 10,000 boxes on a grid and some 10⁸ for half a million, each a cheap one in memory order; the search compares 4.5 a box on that grid but moves the bounds about once a cut, which may be why the sort holds its own on a small scatter.

## Not yet

- The reader that makes a `PlacedBox` of a scene's placements (roadmap G19). It waits for nothing below.
- The protocol method that hands the check boxes an agent wrote: `validate`'s (roadmap A17), after G319, since such boxes can take any shape. It has the turned beams to answer for ([above](#the-search-for-neighbours)).
- The rest of §7.4's placement line: landmarks hidden from view, and the style guide.
- Meshes instead of boxes, for the arch and the crown.
- The scene reader has a check of its own that a prop's base is within a metre of the ground (`systems/renderer/src/scene.cpp`, `k_off_ground_m`); it stays, as a line in the load's log.
