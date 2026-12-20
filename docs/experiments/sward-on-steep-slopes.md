# A sward on ground steeper than its tilt cap (G301)

Roadmap G301, 2026-12-15; built and its cases run 2026-12-16 (batch 97), not yet measured: every
number below is arithmetic on the geometry, and the frames are owed (the capture was looked at on
2026-12-17: [the look](#the-look-2026-12-17)). What was seen
([sward-leaf-floor.md](sward-leaf-floor.md), the morning captures of the meadow's ground at three
times its relief): the far bank's grass stands in rows of steps, at a 2.5 and a 5 mm floor alike.
The sward's placement tips each patch to the ground's normal by at most `max_tilt_deg`, 15 degrees
by default ([flora](../subsystems/flora.md#grass-sward-g90)); on steeper ground a 1 m patch is a
tile tipped by 15 degrees and hung on the slope at its centre, so its downhill edge stands
`(tan a - tan 15) * 0.5 m` over the ground and its uphill edge as far under it: 0.16 m on a 30
degree bank, 0.22 m at 35, 0.46 m at 50. Between two neighbours a metre apart the planes step by
twice that.

## How grass stands on a slope

**A shoot's angle is held against gravity, not against the ground.** The architecture of a
shoot or a tiller is set by its gravitropic set-point angle, the angle to the vertical at which
an organ grows with no net gravitropic response (Digby and Firn 1995, *Plant, Cell and
Environment* 18:1434-1440, the definition as its abstract gives it; read through a search index's
summary, the paper not opened). For grasses the shoot's version is the tiller angle, measured
from the direction opposite gravity (Roychoudhry and Kepinski 2015, *Current Opinion in Plant
Biology*, doi 10.1016/j.pbi.2014.12.004, a review of branch angle control; its definitions as
search results quote them, the text itself not readable here). The organ that keeps the angle in
a grass is the pulvinus at the base of the leaf sheath, which bends a stem laid over back up at
the node (oat, Dayanandan and Kaufman 1984; Chang and Kaufman 2000; both read only as search
summaries, the papers not opened, and no figure of theirs is used: their timings and angles are
unverified here). On a slope the sod follows the ground, because the roots and the tiller bases
are in it, and the shoots above it turn back toward the vertical.

**How far a tiller leans is open.** A published tiller angle in degrees for the meadow's grasses
was looked for (2026-12-15, a handful of searches) and not found: the forage grasses' descriptor
scores growth habit as the mean tiller angle from the vertical on an ordinal 1 to 9 scale, not in
degrees, and studies of ryegrass shoot zenith angles report that tillers stand more erect at high
plant density without a figure in what could be read. The nearest figure found is rice's, a
maximum tiller angle near 10 degrees at heading in one cultivar (a search summary of a mutant
study; the paper not opened, and rice is no meadow species), so it is not pinned either. The cap's
default of 15 stays main's, unsourced; a measured tiller angle for the meadow's species would set
it, and is the open item.

**Canopy models of sloping ground say the same.** The turbid-medium canopy models extended to
sloping terrain keep the stand vertical (Combal et al. 2000, as cited by Li et al. 2026), and the
geometric-optical model that lets its trees grow perpendicular to the ground names that as a
limitation of its own (Li, X. et al., 2026, "GSV-SRTS", *Geoscientific Model Development*
19:3531-3549, doi 10.5194/gmd-19-3531-2026, CC BY 4.0, read). The SCS topographic correction of
satellite reflectance (Gu and Gillespie 1998, *Remote Sensing of Environment*) is built on the
same assumption, vegetation standing vertical on the slope (read only as a search summary). No
number is taken from any of them: what they settle is the form, a vertical stand on a sloped
base.

**So the right sward on a slope** has its base, the roots and the sod, on the ground's plane,
and its leaves standing as they do on the level, leaning from the vertical as far as the species
leans and no further. Main's cap is half of that: it tips the leaves with the ground (by up to the
cap) and leaves the base off it past the cap.

## The forms weighed

Four forms, on a 1 m patch. "Free" means the instance's record changes and no vertex does: the
acceleration structures the chain keeps resident for a mesh, the far field at rest (renderer.md,
"The far field at rest", R152), the cascades' rest pose and the cards all draw a record's change
as it is, while a changed vertex is drawn only where the pool poses the instance (inside
`renderer.flora.field_rest_m`, 120 m, faded over 40).

| Form | Base on the ground | Blades | Gaps from above | Structures | Far rings |
|---|---|---|---|---|---|
| (a) The cap raised, a rotation by the whole slope | yes, every patch | lean with the slope, by up to 50 degrees: against the grounding | a rotated square covers `cos a` of its plan cell: 13 % bare at 30 degrees, 18 % at 35, 36 % at 50, rows wider than the leaves' overhang | free | free |
| (b) A pure vertical shear by the whole gradient, no rotation | yes | upright, but stretched: a leaf leaning 30 degrees uphill is 31 % longer at 35 degrees and 54 % at 50, one leaning downhill 28 % and 43 % shorter, and a width along the gradient `1 / cos a` wider (an 8 mm leaf reads 9.8 mm at 35 degrees, 12.4 mm at 50) | none: a shear keeps x and z, so the plan cell is tiled exactly | free; the scale bound is the shear's norm, 1.41 at 35 degrees and 1.76 at 50 | free |
| (c) Rotate by the whole slope and stand each blade up in the pool | yes | upright near; leaning by the slope past the rest distance, a change of state at its boundary | as (a) | the pool's | as (a), leaning |
| (d) Each blade raised by its root's ground height in the pool (the row's first wording) | near only | upright | none near | the pool's, and the ground's gradient a new input to the pass | stepped again past the rest distance and in every cascade |

**(e), chosen: the cap's turn, then a vertical shear by the rest of the gradient, and each blade
stood back up where the pool poses it.** The placement keeps main's rotation, capped, and names
the gradient the rotation did not take, `l = (|g| - tan cap) * g / |g|`, as a lift; the renderer
draws the record `s W R`, with `W = I + e_y l^T`, so a point keeps its x and z and rises by
`l . (x, z)`. Every root is on the ground's plane, the plan footprint is the cap's own `cos cap`
(97 % at 15 degrees, what main covers at the cap today, so nothing changes at it; on a bank seen
face-on that 3 % is a bare strip every metre, G307, [the plan covered](#the-plan-covered-g307-read-from-the-source)), and every
reader that draws the record draws a base with no step. Inside the rest distance the pool writes
each blade as `s R` alone would draw it on its sheared root (below), so near blades lean by the cap
and are not stretched. Past it the record is drawn sheared by the residual, which is the smaller
shear: a leaf leaning 30 degrees uphill reads about 19 % longer at 35 degrees and 42 % at 50, a
downhill one about 18 % and 36 % shorter (taken from the vertical, the cap's 15 degree tip left
out), from 120 m on, where a 0.3 m leaf is about five pixels tall at 4K at the renderer's 55
degree vertical field of view (a pixel is 5.8 cm there) and about a centimetre wide (below a pixel). The bound on the record's scale is the residual shear's
norm, `(|l| + sqrt(|l|^2 + 4)) / 2`: 1.24 at 35 degrees, 1.56 at 50.

## The stand-up, exactly

With `M = s W R` the record's 3x3, `u = R^T e_y` (world up in the mesh's frame) and
`h = R^T l` (the lift in the mesh's frame), the pool writes a blade's vertex `v` with root `r` as

    p = v - u (h . (v - r)) f

and its normal as `n' = n + h (u . n) f`, with `f` the share the wind's fade gives the root's
distance (`field_fade`). At `f = 1`, `M (p - r) = s R (v - r)`, because `W R = R + e_y h^T` and
`W R u = e_y`: the blade whole, rotated and scaled, standing on its root, which `M` put on the
ground. The normal through the record's cofactors (the resolve's) comes out `R n` for the same
reason. At `f = 0` nothing is written and the record's own vertex is drawn: the hand-over at the
rest distance has no state change. Both vectors are read from the record's rows, because the
rows 0 and 2 of `s W R` are `s R`'s: `u = (row2 x row0) / s^2`, `h = row1 / s - u`. No flag bit
is free in `gfx::InstanceDesc::flags`, so the instance says it is lifted by its shape: the
uniform-scale bit clear, rows 0 and 2 orthogonal and of one length to a part in 10^4, row 1 over
`s` with a unit component along `u` (to 10^-3), and a rise past `k_field_lift_min2`. A
non-uniform scale fails the second test, a mirror the third, an unlifted turn the fourth. The
wind's axis goes into the mesh through `R^T` too (`k = R^T w`), not through the sheared 3x3's
inverse, which would tilt it by the slope and weaken the bend by up to `cos a`.

## What each reader sees

- **The near patches' ray structures.** The pool's positions build the per-frame CLAS, so the
  rays meet the stood-up blades the rasterizers draw. An instance at rest references the mesh's
  resident structures through its TLAS row, which carries the sheared record: the same form the
  rasterizers draw for it. Nothing is rebuilt for a lift.
- **The far rings.** The cards and the cover beneath an edge carry the same lift as the near
  form, so the hand-off by distance hands one base to the other. Past the rest distance the
  sheared form is drawn, with no steps. The cascades cast the rest pose, now sheared: the shadow
  of a bank's grass leans by the residual, as the far draw does.
- **The wind's bend.** Applied about `R^T w` at the blade's root and then stood up, so a gust
  bends a blade on a bank as on the level.
- **The trail and the walker's push.** Both read the root in the frame's space, which is now on
  the ground: on main a downhill root of a 50 degree bank hung up to 0.46 m over it, out of a
  walker's capsule.
- **The cover from above.** The plan cell is covered as it is at the cap, so a bank shows no more
  bare ground than a 15 degree slope does. The tiller density per area of slope is the plan's
  times `cos a`: a 50 degree bank holds 64 % of the level's leaves per square metre of its
  surface. A density per area of slope is not this row's.
- **The 8 mm leaf.** Near, exactly the level's leaf turned by the cap. Far, a width along the
  gradient is drawn through the cap's turn and the residual shear together, `8 cos 15 / cos a`:
  9.4 mm at 35 degrees and 12.0 mm at 50, at a range where a pixel is 5.8 cm.
- **The cull.** The sphere is padded by the sway's bound **plus** `|l|` times the mesh's longest
  blade, which is how far the stand-up moves a vertex after the wind has turned it (a sum, not a
  max: the two moves add; `field_slot_padding`), and the scale bound by the shear's norm; a lifted instance is not of uniform scale, so the cone test skips it. All three only on
  ground past the cap; level ground and every slope under it pay nothing.

## The cap

**The cap is the recipe's lean.** With the lift, `max_tilt_deg` no longer buys a base on the
ground (the lift does, at every slope); it says how far the recipe's leaves lean with the ground.
The grounding says a grass stands vertical, which is a cap of 0; main's default stays 15 so the
bytes of every sward at and under 15 degrees stay main's. A recipe that names its own cap keeps
it. Whether the default becomes 0 is the owner's: it would re-place every sloped sward and change
every picture of one.

## The cases

- `sward: past its cap a patch's base meets the ground with no step between neighbours`
  (`domain/flora/tests/sward_tests.cpp`): on 30, 35 and 50 degree planes, every patch tipped by
  the cap and lifted by `tan a - tan 15` to half a word, every corner of its square on the ground
  to 2 mm, and the step between neighbours' base planes at their midpoint under 2 mm (a patch's
  height is read at the nearest millimetre of its x, 0.6 mm off the plane at 50 degrees), where
  the turn alone steps by more than `(tan a - tan 15) / 2`.
- `sward: at and under its cap a patch is not lifted, and a cap of 0 lifts it whole`: no lift on
  the level, at 10 and at 15 degrees (so the placements are main's), the near form and its card
  with one lift, and a cap of 0 an upright patch lifted by the whole gradient.
- `renderer: a lifted placement is its turn sheared, and no lift is main's record`
  (`systems/renderer/tests/sward_lift_tests.cpp`): with no lift the record is
  `set_instance_placement`'s, byte for byte; with one, the square's corners on the 35 degree
  plane, and the scale bound past the widest stretch a quarter-degree sweep finds, which the
  column-length rule alone would not be.
- `gfx: the pool stands a lifted blade back up whole on its root, and nothing else`: the CPU
  mirror at scale 1 and 2, the blade drawn as the turn alone to 0.1 mm where the sheared one is
  4 cm off, the normal through the cofactors the rest normal turned, a share of 0 the vertex's
  bits, and a turn with no lift, a non-uniform scale, a mirror and a turn stretched along its up
  refused.
- `renderer: a lifted field slot pads by the sway plus the stand-up, and every record lifts`: the
  longest blade from the mesh, the padding the sway's bound plus the stand-up's reach (0.156 m on
  a 35 degree bank with 0.36 m blades), no lift the sway's max to the bit, and `place_instance`'s
  record the lifted one.
- On the device: `deform: a lifted field's pool stands every blade up on its root, as the CPU
  mirror` (`domain/gfx/tests/deform_tests.cpp`), every pool word of a calm lifted field at a share
  of 1 within 1e-5 of `gfx::field_lift_position` (1,111 vertices, the worst 1.4e-6 m; with the
  shader's calls dropped 1,109 wrong); and `renderer: a lifted field patch draws the same ids
  culled and unculled (G301)` (`handoff_tests.cpp`), occlusion and cones on and off.

## The look, 2026-12-17

The far bank of the meadow's ground at three times its relief, batch 97's gated binary beside the
one before it, at the walker's standing and crouched eyes: **the rows of steps are gone at both**,
the grass stands upright out of the bank and follows its curve with no edge between patches. The
pictures are kept in the local folder (`game_engine_local\coordinator\b97\morning\G301\`), never
committed.

## The plan covered (G307, read from the source)

Read on 2026-12-18 from main `dbefd9103`, not run. On a bank past the cap the forest still shows
bare seams a few leaves wide between rows of patches (its need 202, v83 on the same world bytes).
The arithmetic gives one cause. The cap's tip (`patch_rotation`, `sward_placement.cpp`) takes a
root at distance `d` along the gradient to plan `d cos cap`. The shear (`lifted_placement`) keeps
x and z, and the pool's stand-up keeps the root. A patch's roots fill its cell on the level (its
crowns are kept inside it, G257), so past the cap they fill `cos 15° = 0.966` of it along the
gradient. That leaves a strip of `1 - cos 15° = 34.1 mm` in plan between each patch and its
uphill neighbour: 39, 44.5 and 53 mm along the ground at 30, 40 and 50 degrees, five or six 8 mm
leaves. The strip opens across the gradient: by `34.1 cos²ψ` mm across the grid's x edges and
`34.1 sin²ψ` mm across its z edges, for a fall line at ψ to x. At ψ = 45° every cell has 17 mm
borders. No case saw it: the first case above checks the corners of the turned square, which are
already pulled in, and the vertical step at the neighbours' midpoint, which is zero.

One seam worked through: neighbours at 38° and 42°, a metre apart down the fall line (`h'' =
0.119 /m`). Their facing roots stand at plan 0.483 and 0.517, a gap of 34.1 mm. Their base planes
meet at the midpoint with no step, and each edge is 13.9 mm under the hollow's ground, which is
curvature (`h'' / 8` at the cell's edge) and not a gap.

**Which way the seams run (2026-12-18).** The forest's first report had the seams down the fall
line, which this cause cannot open. Its window grab of the owner's mark 4, read again the same
day, has them **across the slope, along the contour**: one a row of patches about a metre apart,
each a few centimetres wide, on a hillside of 27.6 degrees (a plane fitted to the walk's
positions) falling within about 9 degrees of the grid's z axis. That is this strip: across each
z edge the facing roots part by `34.1 cos 9° = 33.7 mm` in plan, **38.0 mm at the ground**
(`/ cos 27.6°`), 33.2 mm of it across the edge; across the x edges they part by 6.0 mm at the
ground, 0.8 mm of it across the edge, which no eye finds.

### The mend: each root stood out to its cell, in the pool (G307, written 2026-12-18)

Written on 2026-12-18. It was built and run on 2026-12-19, and the measured numbers
follow the cases below. Where the pool poses a lifted patch it moves
each blade whole along the base plane, every vertex by its root's offset (`gfx::field_lift_spread`,
deform.slang's `field_lift_apply`):

    Δ = u_xz (u_xz · r) / (u_y (1 + u_y)) · f

With `u = R^T e_y = sin t g_m + cos t e_y` (`t` the tip, `g_m` the uphill direction in the mesh),
that is `(1 / cos t - 1)(g_m · r) g_m · f`, with no square root and no division by a small
`|u_xz|`; through the record, `M Δ = s (1 - cos t)(g_m · r)(g, |g|)`, a move along the ground's
plane that takes the root's plan place from `cos t (g_m · r)` to the level patch's `g_m · r`. The
blade's vertices all move by their root's Δ, so the blade moves whole and no normal changes; a
leaf is not stretched. At a share of 0 Δ is zero, so the rest distance hands over with no change
of state. `field_lift` keeps the factor `1 / (u_y (1 + u_y))` (at most 0.83, since `u_y` is the
cos of a tip of at most 45 degrees; a record tipped past a quarter turn takes none).

**Why the pool and not the record.** Everything that draws the record as it is (the rest pose
past 120 m, the cascades, an entry the pool's budget refused, the resident ray structures) would
need a plan stretch along the gradient. A stretch makes rows 0 and 2 of `s W R` stop being
`s R`'s, which is how `field_lift` knows a lifted instance (every flag bit is taken). So the
record, the placement and G301's cases are unchanged, and the pool, which already moves every
vertex of a lifted patch, moves the blade too.

**The cull's padding.** The spread is a translation the stand-up's reach does not hold: at most
`1 / cos t - 1` (0.0353 at 15 degrees) times the mesh's widest root in plan
(`renderer::flora_root_reach`, 0.707 for a 1 m patch's corner), 24.9 mm at scale 1. The load and
the tail pad a lifted field slot by the sway's bound plus both reaches
(`renderer::field_lift_padding`); the sway's repad reads the slot's stored term and follows.

**What it leaves.**

- **Under the cap.** A slope of 15 degrees or less is turned by the whole slope and never lifted,
  so its plan strip `1 - cos a` stays as main has always drawn it (15 mm at 10 degrees, 34 mm at
  15), and the strip stops at the cap. Closing it there means recognising a tilted, unlifted
  field instance, which costs every field vertex a cross product where level ground pays nothing
  today. That is the owner's question.
- **Past the rest distance** (120 m, faded over 40 m) the record's strip remains: 34 mm against a
  pixel of 5.8 cm at 4K there.
- **Curvature.** A patch's edge sits `h'' / 8` off the ground on a curved bank (15 mm on the hollow
  worked above), which this does not touch: it hides no ground from above.
- **The cascades** cast the record, which still has the strip. Under `--shadows rt` the shadows
  come from the pool's blades.
- The walker's and the trail's root (`instance_point(..., blade.xyz)`) stay the unmoved root, at
  most 25 mm off.

**The cases** (`systems/renderer/tests/sward_lift_tests.cpp`, on the CPU):

- `renderer: a lifted patch's posed roots cover its plan cell, as on the level (G307)`: at 27.6,
  40 and 50 degrees, uphill along x, the diagonal and 81 degrees from x, at two turns, every root
  of a 9 x 9 lattice over the square posed within 0.1 mm of its level plan place and on the
  ground's plane; without the spread the edge roots stand 17.0 to 24.1 mm short, which the case
  checks the fixture has.
- `renderer: on the forest's 27.6 degree bank neighbouring patches meet (G307)`: two neighbours
  on the forest's plane, paired facing roots 37.98 mm apart at the ground across the z edge and
  6.01 mm across the x edge as the record draws them (the pairs slide along the fall line:
  straight across the seam the bare widths are 37.4 and 0.84 mm), under 0.5 mm as the pool poses
  them.
- `renderer: the sward placed past its cap meets its neighbours as the pool poses it`, the case
  over the placement (where the flora capability is linked): the sward placed through the
  registry on a bank of 27.6 degrees steepening by 0.01 a metre, so every +x neighbour's gradient
  differs, each placement handed to its record by `place_scene_instance` and its roots posed by
  `gfx::field_lift_spread`; for every pair of settled lifted patches the strip at the ground
  between their roots, under 0.1 mm posed, at least 38.6 mm as the record draws it. With the
  spread's factor reverted the posed strip is the bare one, and the case fails.
- `renderer: a lifted field slot pads by the spread of its widest root (G307)`: the widest root,
  the spread's reach `1 / cos 15 - 1`, no root moved further than their product, the padding the
  stand-up's reach plus 24.9 mm, and nothing at the cap.
- On the device, `deform: a lifted field's pool stands every blade up on its root, as the CPU
  mirror` (`domain/gfx/tests/deform_tests.cpp`) now tips its record 15 degrees before the shear
  (with no tip `u` is `e_y` and the spread is zero), and holds every pool word to
  `field_lift_position` plus `field_lift_spread`; with the shader's spread dropped, the roots at
  (2, 0.5, -1) and (-3, 0, 2) are 51 and 70 mm off.

G301's four cases are unchanged: none calls the spread or reads a posed root's plan place.

**Measured** (MSVC msvc-debug, 2026-12-19):

- On the forest's 27.6 degree bank, the paired roots across the z edge are 37.97 mm apart as the
  record draws them and 0.0083 mm as the pool poses them. Across the x edge they are 5.99 mm and
  0.052 mm.
- Over the placed bank steepening from 27.6 degrees there are 4,032 settled lifted +x pairs. The
  posed strip is 0.00036 mm at most, and the bare strip at least 38.6 mm.

Each case was made to fail once through CTest.

- With `field_lift`'s spread factor dropped, four of the seven cases in `sward_lift_tests.cpp`
  fail, and the bank's pairs are 37.97 and 5.99 mm apart posed.
- With `field_lift_padding`'s spread term dropped, the slot's padding case fails alone.

The device case is owed, and so is its arm (the shader's spread dropped in `field_lift_apply`).
Neither ran on 2026-12-19. With no driver, the device case skips and the rest of `gfx.2` passes.

## The cost, to be measured

The pool pass runs `field_lift` once a vertex of every field instance: one bit test where it is
of uniform scale (every unlifted sward patch), some forty multiplies, a `field_fade` and two square roots where it is. The cull pads
a lifted instance's spheres. G307's spread adds about eight multiplies and one reciprocal a vertex
of a lifted instance, nothing where none is lifted, nothing resident, and 24.9 mm to a lifted
slot's padding at scale 1, which enters the frustum test and both LOD spheres, so a lifted
patch's cut may shift a little as well. On the CPU, `renderer::field_lift_padding` evaluates the
lift once and returns 0 for an unlifted slot before it reads the mesh's parts (2026-12-20), so
a slot under the cap, written by the tail or the upload, does the work it did before G307; a
case holds that an unlifted slot's padding is +0 whatever the parts hold.
**Not measured**: the cost is owed as a pair at 3840 x 2160, traced primaries and shadows with
the bounce, no upscaler, on the dense slope at its relief (26 to 31 degrees) and at twice it
(about 50 degrees), main against this row, and no figure stands for it until those legs are flown.
The frame is measured by a pair on the meadow's ground at three times its relief (owner's
settings, `--terrain-far 0`, offscreen), main's tip against this one's.
