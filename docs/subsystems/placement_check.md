# placement_check

Layer: domain. Status (2026-12-22): the library and its tests are written, not compiled or run (roadmap G19, and the first of A17's validators; [plan 07 §7.4](../plan/07-content-pipeline.md#74-validation-rules-automatic), [plan 06 §6.6](../plan/06-agent-tooling.md#66-introspection)). Nothing calls it yet: the protocol method and the reader that makes boxes of a scene's placements are the next piece of work.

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
| `placement.unreachable` | it needs access, and no walkable point is within `access_m`, or none of those near it is joined to the start | to the nearest walkable point (`not_connected`), or `access_m` itself (`no_walkable_point`: farther than this) | that point, or the middle of its underside |
| `placement.invalid_box` | a number is not finite, the box is empty, the rotation is zero, or a corner is outside the world | 0 | its position, or zero where that may not be a number |

`Finding::detail` says which way a rule with more than one was broken: `no_walkable_point` or `not_connected`, and for an invalid box `not_finite`, `empty_box`, `no_rotation` or `outside_world`. **The rules' names and the details' are published**: one may be added and none changes. They have the form of the content build's rules, a subject, a dot and what is wrong with it. An invalid box is in no other rule: one bad record costs one finding, not a finding with every neighbour.

**The tolerances are choices**, 0.05 m, 0.05 m and 2 m, and no source is claimed for them: five centimetres is about what a base sunk a little into rough ground hides, and two metres about an arm and a step. They are fields of `CheckConfig`; one that is not a finite number of zero or more is replaced by its default, and the report carries what was used.

**Floating asks the gap at each sample, not the lowest corner against the highest ground.** For a level box they are one number. For a slab laid along a slope they are not: its lowest corner is far under the ground's highest point while its whole underside may hang a metre in the air.

**The ground is asked no more than a metre apart, and 81 times a box at the most**: the corners and the middle always, a grid between them, and past 8 m by 8 m a coarser one that takes its points from the finer side, so a long wall keeps its points along its length. What lies between two samples is not seen — a pit under a box that stands, or a ridge narrower than the step that holds a box said to float — and the tests hold that as a limit. A height that is not finite is no ground: a box with no ground under any sample is counted (`without_ground`) and neither rule is said of it.

**A box rests on another** when its lowest point is within `float_m` of the other's highest, the other begins lower, and their outlines overlap seen from above by more than a millimetre. Whether the other *stands* — on the ground, on something that stands, or because it may float — is settled from the lowest box up in one pass, which is enough for a stack of any height because a holder always begins below what it holds. So a stack is quiet, and when its lowest box is taken away every box over it is found.

**Access is asked along the outline of the underside**, not from the middle: the ground under a hut is not walkable, and the middle of a hut six metres across is farther from the path than its door is. The points stand `access_step_m` apart along each of the four sides, one a side at the least. The default is 1.2 m, the width of the walker a [nav](nav.md) mesh is built for when its caller names none; a mesh built for another is asked at that walker's width. A row of points is centred on its side, so what is left past the whole steps is shared by the two ends, less than half a step each, and each point is worked out from its index and not from the one before. **Nothing but the box bounds the count**: a side is asked once and once more for each whole step in its length, 84 times for a wall of 100 m, and a box a whole region wide with a fine step is as many questions as that says. A step over twice `access_m` leaves stretches of a wall between two points that neither reaches; the default leaves none. A step that is zero, negative, not finite or under a centimetre is replaced by the default. Ground that only the inside of the outline is near is not seen. Where the underside is sunk, the question is asked from the ground. A `CheckNav::start` that is not on the mesh makes everything unreachable, which is the caller's mistake to see.

## Invariants

- **The report does not depend on the order the boxes came in**, byte for byte: findings are sorted by rule, id and other id, a pair is worked out with the smaller id first, and a finding's spare bytes are named and zero.
- **Nor on where the world is**: all of it is in f64, and 420 km from the origin the distances are the same to a millimetre. The ground is asked in whole millimetres, as a scene's ground is.
- **Pairs are found by a sort along one axis**, the one the boxes are spread along the furthest: two boxes apart on it are never compared, and the exact test is run only where their upright bounds meet as well. That bounds a scatter and not every input. Boxes that all overlap along that axis — long beams laid side by side, a pile — are all compared with one another, N(N−1)/2 pairs of bounds, and a case holds that as a limit. `pairs_swept` is where a caller sees it, `pairs_tested` how many reached the exact test.
- **A rule keeps its first `max_per_rule` findings and counts the rest** (`found`, `omitted`): what is left out is what sorts last, never what came last.
- A pair is one finding, `id` the smaller of the two.
- No trigonometry: a rotation is a quaternion, and it need not be of unit length.

## Public API

`domain/placement_check/placement_check.h`: `check(boxes, config, ground, nav)` and its types `PlacedBox`, `CheckConfig`, `CheckGround`, `CheckNav`, `Finding` and `CheckReport`; `rule_name` and `detail_name` for a diagnostic.

- **Flags**: `k_may_float` (a lamp on a wire, a bird), which also lets the box hold up what is on it; `k_may_overlap` (an arch, a tree's crown), which silences a pair when either of the two has it; `k_needs_access`, without which access is not asked. Something meant to be under the ground has no flag: leave it out.
- **The ground** is `scene_gen::HeightFn`'s type, spelled again here so that the module needs no scene; a test holds the two equal. No function is flat ground at 0, as `scene_gen::Ground` has it.
- **The navigation mesh** is two functions and a context.

### Behind the table: the navigation mesh

[nav](nav.md) is a capability, and a module that is not one may not depend on it ([ADR-0027](../adr/0027-additive-capabilities.md)), so the caller writes the two functions. `tests/nav_access_tests.cpp` has them: `nearest` is `NavMesh::find_nearest` with the distance as its half extents, `connected` is `RegionGraph::connected`, and both move a world position into the mesh's own frame first, since the mesh is float32. `connected` is as coarse as the region graph is: two floors of one tile that nothing joins can be told apart only where their regions' bounds are.

## Depends on

base, containers, math, ids. Its tests link [scene_gen](scene_gen.md) for the type's one assertion, and nav where the configuration has it.

## Testing

`placement_check_tests.cpp` has a case a rule, each small enough to work out by hand, and the limits stated above held as limits. Two of its scenes are there to make a shorter check fail: planks turned 45° whose upright bounds overlap by 2.5 m, and two cubes edge to edge that only the cross of their edges parts. `nav_access_tests.cpp` asks the engine's own mesh, 420 km out. No case opens a GPU device.

```powershell
tools/dev.ps1 test -Filter placement_check
```

## Performance notes

Not measured. The bench is two rows, `placement_check.square_scatter/10000` and `/100000`, over flat ground with no navigation mesh. By count: a box costs 5 to 81 ground queries, which is where the time will be over a ground that is not a table, and the sweep's pairs depend on the layout. A square scatter of N boxes with one box a row's width deep costs about √N/2 pairs a box — 495,000 for 10,000 boxes on a grid — so half a million props would sweep some 10⁸ pairs. Where every box overlaps the others along the sweep's axis it is every pair: 49,995,000 for 10,000 boxes, and some 10¹¹ for half a million. A caller with that many checks a region at a time.

## Not yet

- The protocol method, and the reader that makes a `PlacedBox` of a scene's placements.
- The rest of §7.4's placement line: landmarks hidden from view, and the style guide.
- Meshes instead of boxes, for the arch and the crown.
- The scene reader has a check of its own that a prop's base is within a metre of the ground (`systems/renderer/src/scene.cpp`, `k_off_ground_m`); it stays, as a line in the load's log.
