# flora (domain, capability)

## Regeneration and damaged young growth

G126 adds an optional `regeneration` block to `FloraFile` version 10 (following alpine in version 9). It selects a static
juvenile solver for `maple`, `oak`, `birch`, `pine`, `spruce`, `beaked_hazel` and
`red_osier_dogwood`. It replaces the species' adult parameter block, including its age controls;
recipes without it retain their existing canonical key and geometry. Species are resolved through
the existing catalogue. No new capability, renderer pass or per-frame growth state is introduced.
[Research and authored coefficients](../experiments/flora-regeneration.md),
[recipes](../../content/flora/regeneration/README.md), and
[specimen scene](../../content/test-scenes/regeneration/README.md).

```json
{"species":"pine","regeneration":{"seed":42,"height_m":2,
 "leader_loss":0.4,"recovery":0.8}}
```

| Control | Range; default | Meaning |
|---|---|---|
| `seed` | u64; 1 | Independent plant, shoot and leaf streams |
| `height_m` | 0.15..4 m; 0.6 | Reference shoot length before suppression/loss; not a height-from-age prediction |
| `plants` | 1..64; 1 | Plant centres in this mesh; shrubs carry three basal stems per plant |
| `group_radius_m` | 0..8 m; 0 | Centre radius, positive for groups; a single plant stays at the origin; foliage may overhang |
| `suppression` | 0..1; 0 | Shorter extension, relatively wider branches and fewer occupied leaf nodes |
| `leader_loss` | 0..0.8; 0 | Fraction removed from each basal leading axis, with a flat broken tip |
| `recovery` | 0..1; 0 | One replacement episode; needs leader loss, or browsing for oak/hazel/dogwood |
| `browse_height_m` | 0..4 m; 0 | Top of the accessible browse zone |
| `browse_fraction` | 0..1; 0 | Seeded fraction of accessible lateral tips shortened and leaf nodes removed; positive needs a positive height |
| `obstacles` | 0..64; empty | Local spheres: `x_m/y_m/z_m` -16..16 m, `radius_m` 0.01..8 m (default 0.25) |
| `triangle_budget` | 0 or 256..200000; 0 | Source triangles, including the far star; zero uses the species cap |
| `impostor_px` | 0, 128, 256, 512; 128 | Whole-group far atlas tile; zero disables it |

Maple and dogwood carry opposite/decussate leaves; the other broadleaves alternate. Pine and
spruce carry whorled lateral cohorts, with five-needle pine fascicles and spiral spruce needles.
Below 45 cm, established
seedlings carry foliage directly on their main axes. Blade dimensions remain species-sized
through suppression and every budget rung. Needles are narrow two-triangle ribbons at sampled
density; cotyledons and germination are not represented. Juvenile birch has brown stems; it
does not inherit adult white bark.

Leader loss removes attachments above the break. Maple and conifers develop two representative
competing leaders below it; oak, hazel and dogwood recover from low on the surviving stem. Pine
never coppices from the base. Browsing shortens selected lateral axes to 45% and makes their
tips flat; it removes accessible leaf nodes separately. A recovery shoot shorter than 1 mm is
refused explicitly (increase recovery or set it to zero), before floating-point rounding can
collapse its stations. Recovery is a prescribed static episode,
not an estimate of time to heal. Broken faces currently use the stem material without splinters.

Each axis retains 16 longitudinal intervals. Obstacle steering tests every segment swept by its
maximum stem radius plus 1 mm clearance. Leaves whose conservative bounding capsule touches an
obstacle are omitted. A root/attachment inside a solid or a step with no free candidate is an
explicit error; the solver never relocates roots or silently drops structural shoots. The
obstacles are supplied local authoring constraints, not world collision queries. Clearance is
for the rest pose: wind deformation and the far atlas are visual approximations. Instances in
the group are not tested against each other. Author groups with sufficient spacing.

The source budget ladder reduces tube sides 8 -> 6 -> 4 while preserving all axes, structural
parts and blade dimensions; if four sides do not fit, cooking fails with the required count.
Default caps are 12,000 triangles for maple/oak/birch, 18,000 for pine/spruce and 24,000 for
hazel/dogwood. The cap is per whole mesh, including a group, not per plant. The far form is the
existing 32-triangle four-direction sliced tree star, baked from the solved mesh, coverage
dithered and subject to the basal-width handoff floor. Completely defoliated forms have no
star. The ordinary geometry hierarchy simplifies the stems between source and far; all authored
motion/structural metadata is retained. Existing bark/leaf material roles and normal/colour
bakes are used, including external image bytes in the generated-container cache key. Juvenile
conifers use `pine/juvenile_needle` and `spruce/juvenile_needle` (or an explicit `materials.leaf`
binding) so an adult whole-spray alpha image is not stretched over each narrow needle.

Every shoot is a parent-first motion/structural part, under a geometryless root. Only basal stems
at least 12.5 mm in radius are colliders; none is load-bearing. The existing species catalogue
supplies wind and shadow policy. Small seedlings still use the tree/shrub caster policy: this
extension does not add a reduced-distance juvenile shadow policy. The mesh is `essential`;
scene authors may place it directly or through an existing placement generator. There is no
new recruitment/density placement solver. Memory consists of existing cooked geometry, motion
and structure records; no new hot type or instance-side allocation is added.

Public cold API: `regeneration_profiles`, `regeneration_profile`, `regeneration_in_range`,
`regeneration_collides`, and `solve_regeneration` in `domain/flora/regeneration.h`.
`k_regeneration_version` invalidates only opt-in juvenile recipes. `ENGINE_WITH_FLORA` owns the
schema, solver and registry path; disabling it removes the feature without adding dependencies.
Tests in `regeneration_tests.cpp` cover all seven profiles, dimensions, damage, clearance,
budget refusal and round trips; `determinism_tests.cpp` pins all cooked sections and checks
5/20/60/200 m extracted forms. Run `tools/dev.ps1 test -Affected` and the matching Linux module
tests before handoff.

## Grass sward (G90)

`engine.flora.Sward` in a `.flora.json` (`species: "sward"`) builds grass as square patches,
distinct from the unchanged Tuft solver. [Grounding and limitations](../experiments/grass-sward.md)
record the ten botanical profiles, field tiller counts, source dimensions and rendering papers;
[grass for a whole world](../experiments/grass-kinds.md) (G235) the kinds a world needs, mown turf first, and the plan.
[The trail a walker leaves](../experiments/trail-in-cover.md) (W222) lays a walked sward down along the way it was walked, behind `renderer.trail.enabled`.
`card_tile_coverage` (G248, on since G266, out of the key when off) builds the cards' colour
atlas with each tile's coverage held at every level on its own ([texture: an atlas of tiles](texture.md#an-atlas-of-tiles)),
where the whole atlas's hold drew the cards at about half the near form's cover on the rasterizer.
The public pure API is `sward_profiles`, `sward_profile`, `sward_in_range`, `solve_sward` and
`bake_sward_ground`, `bake_sward_ground_over` (G141) and `measure_sward_coverage` in `domain/flora/sward.h`. `k_sward_version` keys only sward output; adding it
does not invalidate or change accepted tree/understory meshes. The shared catalogue has one
`sward` kind whose motion kind is `field` and whose caster policy is "never traced, the nearest
cascade only, its rest pose" (R95, 2026-10-25): the renderer poses its blades on the GPU from a
travelling gust field with no CPU state and no pose table, at Tuft's blade compliance (0.20), and
the CPU poser no longer sees a sward ([renderer: the field kind](renderer.md#the-field-kind)).

**The placement's patches are turned, moved and tipped, each from its cell's hash** (2026-11-05,
`src/sward_placement.cpp`; the v31 hand-off's "banding": every patch at its cell's exact centre,
identity rotation, so the cards faced world X and Z everywhere and on a slope stepped in rows). From
independent streams of the placement's existing hash `random` (world seed, entry seed, cell ID: so
the field is identical in every ring and no request order participates):

- **A yaw**, uniform in [0, 2π), about the patch's own axis; **where the cell's mask code is a
  class's (ring 0: every cell), the near form turns by quarters with no jitter, so the patches tile, and its card keeps
  the free yaw against the banding** ([G257](../experiments/grass-sward.md#cells-that-tile-and-a-ground-image-that-wraps)).
- **A jitter** of the patch's centre up to a quarter cell a side. The bound is chosen so that
  neighbours' edges stay within half a cell of touching (their leaves overhang the rest) and so the
  exclusion stays exact: a square patch's half-diagonal is the same at any yaw, so the exclusion
  against an earlier structure's footprint (radius plus the cell's half-diagonal) is now tested at
  the *moved* centre, and the whole patch still clears it. The density interpolation (the
  unbiased pick between adjacent classes) is untouched, and so is the mask lookup, which stays at
  the cell's centre.
- **A tilt to the ground's normal**, from central differences of the ground half a cell to each
  side of the moved centre (the scale the patch covers), composed after the yaw and **capped** by
  `max_tilt_deg` (0 to 45, default 15). **The trade:** a tilted patch leans its blades with it,
  and grass grows vertical, so the cap is **the recipe's lean**: how far its blades may lean with
  the ground, never further. The scale stays 1: silently scaling real leaf dimensions is
  forbidden. A cap of 0: blades upright, the base lifted by the whole gradient.
- **Past the cap, a lift** (G301, 2026-12-15;
  [sward on steep slopes](../experiments/sward-on-steep-slopes.md)). Until G301 a patch on ground
  steeper than its cap was a tile tipped by the cap, its downhill edge hanging `(tan a - tan cap)`
  times its half-width over the ground (0.46 m at 50 degrees): a bank read as rows of steps. The
  placement now names the rest of the ground's gradient, `(|g| - tan cap)` along it, in
  `scene_gen::Placement::lift` (two words of 1/8192, `scene_gen::GroundSlope`), and the renderer
  draws it as a vertical shear after the turn (`renderer::place_scene_instance`), so the patch's
  base lies on the ground's plane and meets its neighbours with no step. Where the pool poses the
  patch (inside the field's rest distance), each blade is stood back up whole on its sheared root
  (`gfx::field_lift`, deform.slang), so the blades lean by the cap and are not stretched; past it
  the record's sheared form is drawn as it is, a pixel's difference at that range. At and under
  the cap the lift is zero and the placement, the record and the picture are the bytes they were.
  The near form, its card and the cover beneath an edge carry the same lift; a forb stands at one
  point and takes none. The cap is the recipe's: a recipe that names its own keeps it, and a cap
  of 0 gives upright blades on a base lifted by the whole gradient. Read from the source (G307,
  2026-12-18): the tip still draws the roots at `cos cap` of their cell along the gradient, a
  34 mm strip a metre past a 15 degree cap, which shows on a bank seen face-on; the pool moves
  each posed blade whole along the base plane to its root's plan place (built 2026-12-19;
  [the plan covered](../experiments/sward-on-steep-slopes.md#the-plan-covered-g307-read-from-the-source)).

**Where it does not grow (G135, 2026-11-08).** The patch's *moved* centre is asked of the scene's exclusion ([scene_gen](scene_gen.md#exclusion)) after the earlier-footprint test: no patch in a terrain hole, in a stream's bed and banks (half the water's width plus the dressed bank's reach, 0.25 w + 0.4 m) or under water. Beyond a stream's bank the mask's density is multiplied by a **riparian factor**, 0.2 at the bank's edge rising on a smoothstep to 1 over 3 m, before the density classes are interpolated, so grass on a bank is sparser and falls to the shorter, thinner classes (the patch's blades are never scaled, as above, so the height falls through the class it is drawn from). The curve is a design choice with a stated default, not a fit: riparian vegetation changes structure over a few metres across a bank with disturbance and moisture (Naiman and Decamps 1997); the numbers are `k_riparian_floor` and `k_riparian_reach_m` in `exclusion.h` to be tuned by eye. A scene with no holes, channels or water hands the placement no exclusion and places every patch it did, to the bit (`sward_exclusion_tests.cpp`).

**One read of each mask tile a call covers (T172-2, 2026-11-18).** The cells are walked x within z, so a row of cells crosses every mask tile of its row of mask tiles and the next row crosses them again; keeping only the last tile read, a 64 m tile of 1 m cells over the forest's 8 m mask tiles asked the level for its 64 tiles 512 times, and every ask is a turn of the level's one lock and, with other threads reading elsewhere, a refill of its read window ([scene_collision](scene_collision.md#ahead-of-a-running-walker), "Where the sward's tile waits"). `tile` keeps the whole row of mask tiles the cells are in, each read when a cell first needs it, so each is read once, in the archive's order; the words are the same, so the placements are too (`sward: a tile reads each mask tile it covers once, and places by the right one`). With a startup trace on, each call ends in a `sward split` stage whose detail is its wall time by part.

Every existing sward scene's placements therefore move: each patch is shifted by up to 25 cm a
side and turned, and on a slope tipped by up to the cap, so their pictures change (the field's
density and ID order do not).

A cell is 1 or 2 m, centred on its anchor. Natural blade dimensions stay within the profile's
source ranges. Sward v2 groups `leaves_per_tiller` (1–8, default 4) into a common basal shoot,
and `tillers_per_clump` (1–32, default 4) around a crown. `clumpiness` (0–1, default 0.35)
blends dispersed shoots toward `clump_radius_m` (0–0.25 m, default 0.06); boundary correction
moves entire crowns to keep shared roots intact. Only roots are confined to the cell; leaves overhang naturally, and actual mesh bounds include them. Confining leaves produced bald seams. `growth_min` (0–growth) sets the lower natural
length fraction, useful for mature dense stands. These are authored sampling controls; they do
not claim a measured biological shoot count or full reproductive morphology.

`cut_height_m` (0–1 m, zero disables) clips leaves at a horizontal cutting plane, preserving
width and leaving a flat end. `cut_variation` (0–0.9) varies that plane per leaf for uneven
grazing. It does not scale whole blades down or regrow pointed tips. A clipped leaf may be
shorter than the natural source range. Both rungs sample the taper shoulder; coarse ribbons
retain every shoot and reduce curve tessellation. Sixteen spatial bake groups/m² each have
three orthogonal cards, 128-pixel tiles and one-texel margins. `fit_lods` (default true) fits coarse width (0.75–1.25 scale) and card alpha cutoff at cook time against four 128-pixel near projections; the public 256-pixel probe checks the result independently. `card_cutoff` is the initial fit candidate, or the exact cutoff when fitting is off. Fitting preserves near geometry and costs no runtime work. It fits covered area, not pixelwise silhouettes or parallax. Coverage acceptance is measured,
not implied by those geometry counts. **The levels nest by bake group and are never decimated**
(G236, `k_sward_version` 9): a group's blades and its coarse ribbons are one sub-tree of
`build_cluster_lod_hierarchy` and the cards one element over all of them, so the blades hand over
on the sphere of the coarse level's cluster group above them (one bake group each at the default
recipe, whose group's ribbons fill more than a cluster) and the card rung clusters as three, as
before. The coarse rung's coverage error is its geometric error times the foliage threshold's
default (0.0599976 m as a half float for 12 mm), so the blades go to it where it is a pixel off
(24.75 to 25.5 m at 3840 x 2160, inside the 21 to 29 m hand-off band; 12.25 m at 1080 rows), not
five times nearer. That is the geometric rule only while `renderer.lod.foliage_px` is at most five
times `lod_px`: at 10 px the step comes back at half the distance. Above about 2,500 rows the near
form never draws the coarse rung
([the steps, measured](../experiments/grass-sward.md#the-steps-between-the-swards-levels-g236)).

**`sliver` (G255, off by default)** draws every near leaf as one triangle (two where cut), its base the
leaf's width and its apex the tip, and every coarse blade as one sliver a shoot at the shoot's summed
leaf width, so `blades_m2` may reach 32,768 and a fine-leaved grass can hide its ground; a patch names
at most 65,535 motion parts (a vertex's 16 bits), and a recipe that leaves it off cooks the same bytes
under the same key, since `canonical_flora_json` writes the field only when it is on
([the design and its cost](../experiments/grass-kinds.md#the-design-costed)).
**`coarse_crown` and `shared_base` (G256, off, each needs `sliver`)**: the coarse rung draws one
sliver a crown, drawn by its first leaf in each bake group the crown reaches so the levels still nest
by group; and a shoot's near leaves stand on one base edge at the mean of their widths (a grass
shoot's leaves are distichous), n + 2 vertices a shoot instead of 3n, so a cluster's 64 vertices hold
about twice the triangles, though its primary rays measured slower on the meadow, so it stays off.
A known fault of that form: the two base vertices are the shoot's first leaf's, so every leaf of the
shoot takes that leaf's hue and age at its base (a straw leaf on a green base, and the reverse) and
its base normal, whose vertical part is reversed for a leaf of the opposite rank.
Both are left out of the canonical text when off
([built and measured](../experiments/grass-kinds.md#a-coarse-blade-a-crown-g256)).
The suite's case holds their counts; their covers, which need the fit and four views of every rung
(minutes in `msvc-debug`), are a case skipped unless `ENGINE_SWARD_LONG_CASES=1`, which no suite,
gate or CI sets: run it on a change to the coarse rung, the crown's blade or `fit_lods`.
**`coarse_drawn_axis` (G258, off, needs `sliver`)**: a coarse blade stands on one of the leaves it stands
for, drawn by the seed in proportion to their widths, not on the first and most upright, so the blades
lean and reach as the near leaves do at the same triangles; it takes that leaf's part, hue and age, and
a blade that stands for one leaf does not move. Left out of the canonical text when off
([why](../experiments/grass-kinds.md#a-coarse-blade-on-a-leaf-drawn-from-its-crown-g258)).
**`species_habit` (G261, off)**: each leaf rises up its shoot's erect sheath and its blade leaves at
its species' angle from upright, the youngest near upright and the oldest at the species' widest,
in place of the lean and droop from the root that splay a short shoot flat; only for the species
whose stance was read (mat-grass; red fescue, whose angles are chosen, since its 45° read is the
flag leaf's) and bent, which takes red fescue's, and left out of
the canonical text when off ([the reading](../experiments/grass-kinds.md#a-shoot-that-stands-as-its-species-does-g261)).
**The near leaf's floor (G265, `k_sward_version` 10)**: a drawn leaf's mean width is never under
the floor, G265's the short sod's (bent's) 2.5 mm, which the owner took as the finest leaf
that reads as grass (1.6 px where a standing eye first sees the ground at 3840 x 2160). A profile
whose mean width is under it (red fescue and mat-grass, 10/3; wavy hair-grass, 50/11) draws one leaf
in that many by index at that many times its width (`sward_drawn_width_scale`), so its leaf area and
its cover from above hold and its near rung carries that many times fewer triangles; the species'
measured width stays in its profile, the coarse rung keeps its error (twice the species' widest
leaf, so the hand-off stays where it was) and its blades (a shoot's or a crown's summed width), and
every other profile solves the geometry it did (its key moves with the version). `species_width` (off, left out of the key when off)
draws the species' own width as a reference
([the floor and the trade](../experiments/grass-kinds.md#8-a-near-blade-no-finer-than-the-eye-can-hold-g265)).
**A recipe names its own floor (G298)**: `leaf_floor_mm`, 2.5 to 16 mm, 0 (left out of the key)
for the engine's; under 2.5 (`k_sward_leaf_floor_min_mm`) is refused, and so is a floor beside
`species_width` ([the recipe's floor](../experiments/sward-leaf-floor.md)).
**The engine's floor is 8 mm, 5 mm where the sward is short (G302, `k_sward_version` 11)**
([the rule](../experiments/sward-leaf-floor.md#the-rule-8-mm-5-mm-where-the-sward-is-short)): a
recipe naming no floor draws to `sward_default_leaf_floor_m`, 5 mm where `sward_drawn_height_m`
(its lower cut, else its leaf at mid-growth) is under 10 cm, else 8 mm. A floor named is kept; no
floor named cooks the bytes of naming the rule's, and 2.5 mm named the old default's.
**The near sward's caster rung** (G274): `caster_leaves`, 0 (left out of the key, today's
container) or 2 to 8 without `sliver`, cooks a rung that no picture draws, for the sun's rays
through the near blades alone. It is a pruned stand: one drawn leaf in that many kept on its own
axis at two segments and widened to carry the leaf area of the leaves it stands for, posed by its
own part. The kept leaves are chosen farthest first by the distance a sun ray sees between two
leaves (the most their fine axes lie apart at one row), so a leaf stands for its likes nearby on
any shoot; consecutive leaves of one shoot stand in opposite ranks and would lie most of a leaf
apart. Its error is measured at the cook (the largest distance from a drawn leaf to the kept one
standing for it, plus half the width the ribbon adds), lifted just over the coarse rung's, and a
rung that cannot stand under the cards' error is not built: at the 8 mm leaf floor, on G237's
recipe one in three measured 0.229 m against the cards' 0.35, and the default recipe builds none
(0.110 m at one in two and 0.168 at one in three, over its cards' 0.10). The cook's
provenance says whether it was built, its leaves, triangles and error. It is a part of its own in
the container, built over the solver's whole vertex array like the drawn part, so the container
reads the sward's per-vertex attributes by a cluster vertex's source modulo the solver's vertex
count, as the motion records are read; its clusters are marked by geometry's `make_caster_rung`
([geometry](geometry.md#a-rung-the-picture-never-draws)); `renderer.sward.caster_error_m` at or
past its error and under the cards' casts it in place of the coarse ribbons
([grass shadows, section 11](../experiments/grass-shadows-g249.md#11-a-rung-for-the-suns-rays-g274)).
It is not counted in the report's triangles or the budget, since it is never drawn.
**The patch's own leaf area** (G304): `leaf_area_record` (`engine.flora.Sward` version 13, off,
left out of the key) states in the container's section 59 the drawn near blades' leaf area index and the
canopy's of the recipe's own form (the two the ground's bake dims its floor by,
[geometry](geometry.md#leaf-area)); no triangle, image or level moves. It is for the canopy's light
law ([grass shadows, section 12](../experiments/grass-shadows-g249.md#12-the-canopys-own-attenuation-g250)).
It is off because on it changes every cooked sward's key and nothing drawn by default. A ground baked
over another form (`engine-content flora --sward-form`) still records the recipe's form's canopy: the
record is the blades' container's, and the bake's form is the ground's. The canopy is the form's
whatever the recipe's `density`, as the bake takes it, and `distance.clusters` and each of `card_steps`'
thinner cards carry a copy of the record: the near blades' drawn area, not the card's.
The 2400/m² default budget still counts every emitted level and refuses an insufficient cap.
Uncut default patches cost 1280 near + 768 coarse + at most 96 card triangles at 2.5 mm; at the
engine's 8 mm the default ryegrass draws one leaf in two. Dense candidate
recipes explicitly request a larger cap; no default quality tier silently spends that budget.
[Meadow recipes](../../content/test-scenes/meadow/README.md) cover dense/tall, sparse crowns,
mown, grazed and authored worn areas. `tools/sward-showcase.ps1` cooks their small isolated stands
outside the repository and can capture near/card forms with matching cameras. These tests judge
silhouette, coverage and repetition before later AO/atmosphere/postprocessing improvements.
A sward contributes no collision-proxy triangles: its catalogue kind is `field`, including blade
part zero, and `field`/`none` species have no collider parts (G90, 2026-10-26;
[collision rule](scene_collision.md#owned-data)). The dense-sward test excludes 4,800 triangles
from 400 flagless parentless parts; its paired flagged tree trunk still stops the walker.
The forest POC's recorded-route grass-on/off investigation remains the POC session's to resume.

Every blade has a parentless motion part; coarse blades reuse it and clumps add parentless
parts. Section 36 is linear arc fraction, not squared flex; the posing formula applies the bend.
Section 37 has no load-bearing or collider flags. Section 41 is ao/thickness/hue/age, four
unorm8 bytes per **cluster** vertex after page reordering. Phase needs no stored attribute.
The resolve reads its ao, hue and age behind `renderer.sward.vertex_shade`, off by default (G245,
[grass kinds](../experiments/grass-kinds.md), section 10);
thickness is read by nothing. `renderer.sward.card_law`, off, tells a card by them (G305, [the
law](../experiments/grass-sward.md#the-cards-law-g305)). UVs cover each blade, and cards address
their own atlas rectangle.

**A seed mix (G238)**: `mix` names up to three kinds beside `species` (`k_sward_mix_most`), each
with its share of the patch's crowns, the lead taking what they leave; five lawn profiles join the
table (`kentucky_bluegrass`, `creeping_bentgrass`, `chewings_fescue`, `hard_fescue`,
`annual_bluegrass`). A crown is one kind, the kinds' crowns their shares to one crown by the largest
remainder, dealt by a shuffle in a stream of its own (`sward_crown_kinds`); each leaf takes its
kind's ranges, stance and widening against the floor, counted along its own kind's leaves; the
coarse and card errors are the kinds' widest and longest leaves at their shares (the lead's with no
mix), the far forms' size the longest kind's, and the ground's undrawn leaves and height scale
(`sward_height_scale_m`) the kinds'; a cook's provenance adds each kind's `drawn_width_scales`
(`sward_kind_drawn_width_scale`). Shares beside the lead sum to at most 0.99, with a millionth of
slack for their f32s. A sod's only; empty is every recipe before it, its bytes
and its key unchanged, so `k_sward_version` does not move. Every kind's section 41 has the same
range, so the kinds' colour is still a cook's to give ([a lawn of several kinds](../experiments/grass-kinds.md#9-a-lawn-of-several-kinds-g238);
recipes in [`content/test-scenes/lawn/`](../../content/test-scenes/lawn/README.md)).
`engine-content flora patch.flora.json patch.clusters --no-materials --sward-assets <outside-dir>`
also writes a 256² top-view colour/normal/height/roughness set, a `distance.clusters` cut at
20 m (projection scale 2160, 1000 px geometric/coverage thresholds, fade 0.1), and `provenance.json`.
It remaps motion and section 41 with `LodFormMap`; the form records a distinct build key. The
ground is the top view composed over a floor of thatch, moss and soil (G141, "The ground under the
sward", below), its blades at the blade's roughness 0.7 and the floor between them at the floor's.
The deliberately
permissive cut selects the authored card rung; the cook rejects any retained non-card cluster.
This is a ring policy, **not** a one-pixel error guarantee.
A recipe's `card_steps` (G275; 0 to 15, 0 none and out of the key) adds that many thinner cards,
`distance-sNN.clusters`, NN sixteenths of the drawn leaves, nested, over the card's one atlas.
Blades and cards keep roughness 0.7. External material overrides are refused for sward to preserve the bake's source.
Generated files stay outside
the checkout. The optional `bake_level` depth output leaves existing atlas bytes unchanged.

The `sward` placement generator reads `SwardPlacements`: a bounded tile window, 1/2 m cells,
the mask's **palette** layer index, and ascending density families of near/card mesh paths.
The same cooked `TerrainMaskPaint` is the runtime density field. Ring 1 picks a class by
cell hash, or with `far_share` on (G275, off by default; its families name `steps`) draws the card's
cooked step nearest the paint's share, which is then an even inner cell's card too
([the far card's steps](../experiments/grass-sward.md#the-far-cards-steps-g275)); ring 0 and a whole read draw the class above, thinned in the cell (G272), and a 1 m
cell a painted edge crosses draws the class at its densest point with a feathered line across
its square, fit to the paint at nine points (G278, bit 7 of `Placement::handoff`, its card
thinned evenly to the line's mean; [grass sward](../experiments/grass-sward.md#a-painted-edge-that-is-not-the-cell-grid)).
The line lays the paint's rise above the cell's thinnest point; where that point is a thinner
cover and not bare ground the cell places a second patch beneath the edge's, that point's class
thinned evenly to it, with the cell's id (G282, [a step between two
covers](../experiments/grass-sward.md#a-step-between-two-covers)).
`paint_blocks` (G308, off) lays an uneven cell's paint in a
block of 12.5 cm texels instead ([brush paint](../experiments/sward-brush-paint.md#stage-1-as-built-2026-12-19)):
since stage 2 (2026-12-20) the patch carries the block's mean as its thinning code, the inner
ring's card a block of its own in its own frame, the whole read carries the blocks, and the
renderer reads a read-whole scene's blocks part by part; it stays off until a streamed tile's
blocks reach the renderer ([stage 2](../experiments/sward-brush-paint.md#stage-2-as-built)).
`handoff_leaf_px` (G246, off) gives the entry its own near-to-card band, centred where its drawn leaf
(`leaf_width_mm`, a cook's `drawn_leaf_width_mm`) covers that many pixels and `handoff_fade` of the
distance wide; no placement moves ([the band](../experiments/sward-band-by-leaf-width.md)).
The finite lattice gives collision-free nonzero u32 IDs, one a cell (the cover beneath an edge
shares its cell's); windows exceeding that ID space are refused. **Ring 0 places each patch twice** (G136, 2026-11-08): its near form, named
`k_handoff_near`, and after every near form its card, `k_handoff_far`, at the same place and turn
and with the same id; ring 1 the card alone, with no role; later rings return empty; a read
outside a streamed world (`expand`, the whole read) places the near form alone, as it did. The renderer hands the two over across a band of distance
from the eye instead of at the inner ring's tile edge — the near form's blades thinning out as the
card's bake groups thicken in over `renderer.flora.sward_near_m` ± `sward_fade_m` / 2 (25 ± 4 m),
and a tile's blades fading in over 30 frames when it comes into the inner ring
([renderer](renderer.md#the-hand-off-by-distance)). Until this date the switch was a straight line
along a 64 m tile's edge, as close as a few metres at a tile's corner, that jumped as the walker
crossed a tile. **The inner ring has to reach past the band's end** (a ring of `r` tiles reaches
`64 r − 45.3` m at the least), or the near form still ends at its edge there: **a world author
sets the inner ring to at least `(sward_near_m + sward_fade_m / 2 + 45.3) / 64` tiles, 1.2 for the
defaults** (v36's 0.75 is sure of 16 m along an axis and 2.7 m at a tile's corner, short of the band); the card in ring 2
that the brief proposed is not placed, because ring 2 holds about ten times ring 1's tiles and the
pair budget already withholds tiles in the owner's 4K run (renderer.md, "The pair accounting").
Shade and excluded regions can be cooked into paint before runtime, so the generator does not
apply those factors twice. The meadow cook uses an authored canopy-light proxy and mask regions;
stature by wetness, slope and shade is the growth-form rule below (G137), and colour by wetness a
class's wetter families (G168, below). Earlier
footprints exclude the entire patch, but do not repaint the ground beneath the exclusion.
Place this entry last: the host still derives footprints from mesh bounds, so a zero-footprint
override needs an engine seam. It is not hidden behind the collider flag.

### Growth forms by site (G137)

**Four forms, as recipes** ([grounding](../experiments/grass-sward.md#growth-forms-the-stature-rule-and-the-meadows-forbs-g137-2026-11-08)):
tall sod, tall tussock, short sod and short tussock (`content/test-scenes/meadow/tall-sod`,
`tall-tussock`, `short-sod`, `short-tussock.flora.json`), each from a source-bounded profile — red
fescue, tufted hair-grass (`tufted_hairgrass`, new), bent and mat-grass (`mat_grass`, new). Sward v3
adds what a tussock needs and the old knobs could not say, and `k_sward_version` was 6 (7 since
G138's band, below):

- `tussock_spacing_m` (0, or 0.2–1 m and at least two `clump_radius_m`): the blades gather on a
  lattice of crowns at this spacing, `round(cell / spacing)` a side, each crown holding its share of
  the blades within `clump_radius_m` of its centre. A crown moves at most 0.4 of what the spacing
  leaves beyond its radius, so neighbours' roots stay at least a fifth of (spacing − 2 radius) apart
  (a quarter, the first try, left the crowns in visible rows on v36): the ground between them shows. Its tillers keep their shared roots as the sod's do. Crowns placed by a grounded pattern with no lattice, and agreeing across cells, are designed on [G299's page](../experiments/sward-crowns-grounding.md).
- `crown_base_m` (0–0.3 m, a tussock's only): a crown's roots rise on a dome, its centre this high and
  its rim at the ground — the raised base of an old tussock, hidden by the outer leaves.
- `between_share` (0–0.9, a tussock's only) and `between_growth` (0–1, default 0.25): that share of the
  blades is short turf spread anywhere in the cell, single leaves from the bottom `between_growth` of
  the profile's range.

With `tussock_spacing_m` 0 the sod layout is the bytes it was (the variant family's pins in
`sward_tests.cpp` hold it, and the forms tests compare a recipe spelling every new field at its
default).

**Crowns on no lattice: the pattern (G299, stage 1, 2026-12-16).** `engine.flora.Sward` 9 adds
`crown_pattern` (`lattice`, the default, or `corners`) and four fields beside it, a tussock's only,
each left out of the canonical text at its default, so no recipe's key or bytes move and
`k_sward_version` does not. The solve reads a tussock's crown centres from `sward_crown_centres`
(`sward.h`): G137's lattice in its own arithmetic, or the corner tile `crown_corners` of a set of
sixteen, no two crowns nearer than the inhibition distance (at most 0.32 of the cell) at the mean
density `1 / tussock_spacing_m²`, its crowns near an edge or a corner a function of that edge's or
corner's colours alone, so they repeat exactly at whole vectors of the cell: on the tall tussock
about 1.24 twins a crown at the cell and as many at `√2` cells, which no stand has. A crown holds the leaves a crown holds at the mean density, so a tile's leaves follow
its crowns (the cook sizes `triangle_budget` to the set's largest tile), and a corner tile's crowns
are never moved in from the cell's edge. Why each step is shaped as it is, the counts and the cases:
[the grounding page](../experiments/sward-crowns-grounding.md#32-the-crown-pattern-in-the-solve).
Placing the tiles, the classes nested and the owner's questions are later stages.

**The form by site, per cell.** A `SwardFamily` names its `form` (`any`, the default, or one of the
four); an entry names forms for every family or none (refused otherwise), and each form's density
classes ascend to weight 1 on their own. Where it names them, the placement asks the **stature rule**
(`SwardStature` in the entry, `sward_site_form` in `sward.h`) at the patch's moved centre and then
interpolates the density between that form's classes as before. Its inputs are the cell's site (G140,
2026-11-10): the wetness is the meadow rule's, `(F − moisture_base) / (9 − moisture_base)` from the
moisture F the site's distances to water, heat load, slope and curvature and the mask's wet band give
([The meadow community](#the-meadow-community-g140)), where until G140 it was the mask's wetness or a
stream's nearness over the 3 m riparian reach; the slope is the site's (central differences 5 m either
side, `scene_gen::k_site_step_mm`) where it was half a cell's, its angle the sward's own arctangent
(`sward_atan`, below); the weight of the palette layer `shade_layer` where the paint has one
(255, the default, none — v36's paint has no such layer); and two value noises of the place on a
`mosaic_m` lattice (20 m) seeded from the world's and the entry's seeds. Scores and defaults are in the
grounding page. A form the entry has no family for falls to the nearest it has: the other habit, then
the other stature, then both. Everything is a function of the cell and the fields, so the ring and the
request order never participate. **An entry that names no forms and no forbs places exactly what it
did**: the family pick is the same arithmetic over a list that is every family (the forms tests pin
eeb8077c's placements of a graded, sloped tile to the bit).

**A class by the cell's wetness (G168)**: a family that repeats its form's last density with a greater
`site_wet` is that class grown wetter. Paint and form pick the class as before; the cell's wetness (the
stature rule's) then picks among its families, mixing the two either side of it by the cell's hash
(stream 15), the same for the near form, its card or a card's step (G275) in either ring, and the cover
beneath an edge. A recipe's own `site_wet` halves its standing dead at 1, a design value, and gives its
floor more moss
([why](../experiments/meadow-community.md#the-wet-margins-colour-g168)).
The author keeps the two `site_wet`s equal: nothing compares them. An entry that repeats no density
reads none of it; one that does and names no form or community reads the site of each cell it draws.

**The slope is measured with no call to the C library** (G138; the 2026-11-09 review's defect 5). A
form decided on a slope is placement output that has to be the same bits on every toolchain, and
`std::atan` is the C library's, rounded differently by MSVC's UCRT and glibc in the last place, so a
cell whose slope sits on a threshold could take one form on Windows and another on Linux. The
stature rule's slope and the patch's lean (`patch_rotation`'s tilt) both take the angle from
`sward_atan` (`sward.h`): fdlibm's arctangent (Sun, 1993; the reference glibc's and FreeBSD's descend
from) written in `sward.cpp` from IEEE `+ − × ÷` with its coefficients as bit patterns, fdlibm's
stated error under 1 ulp, measured at most 1 ulp from MSVC's `std::atan` over gradients 0–16, the
reduction's breakpoints and 10⁻³⁰–10³⁰ (the forms tests hold it to 2). It replaced the C library's
call without moving a pin: the forms tests' pins and the placement's tilt tests are unchanged, and
`determinism_tests.cpp` pins the arctangent's bits and the forms of a tile whose slope rises from 5° to
40° across both thresholds, taken on MSVC, so the Linux containers prove GCC and Clang at v3 and v2
decide the same forms. The angle stays the sward's and not `core/math`'s, because a capability does
not edit `core/`; a second caller would be the reason to move it there as `det::atan`. The patch's turn
itself is still `quat_from_axis_angle`'s `std::sin`, which places no form and is outside the pins.

**Where two forms meet** (G138; [grounding](../experiments/grass-sward.md#where-two-forms-meet-the-transition-band-g138-2026-11-09)).
G137 took a score's sign, so a tall patch met a short one along the mosaic's zero contour, a sharp
curve; a meadow's tall and short patches grade over a few metres. `SwardStature::band_m` (metres,
0..`mosaic_m`, default **3**) is the width over which they do: along a transect across a boundary, the
share of one form falls from 95 % to 5 % over `band_m`, the same rule for both of the rule's axes.

- *How metres become score.* A score is not in metres, so the band reads a cell's distance from the
  boundary as its score over the score's local gradient, and the gradient is the mosaic noise's — the
  term that draws a meadow's patches — times `2 |noise|`. `sward_mosaic_noise_gradient` returns the
  noise's value (the same bits `sward_mosaic_noise` gives) and its gradient from the same four lattice
  nodes, the derivative of the smoothstep-bilinear interpolation, so the band costs **no further hash
  of the noise and no further sample of the ground or the mask**.
- *The draw.* A cell takes the score's positive form when its own uniform (stream 10 of the patch's hash
  for tall, 11 for tussock) is below `smoothstep(1/2 + k_sward_band_span · score / (band_m · gradient))`,
  `k_sward_band_span` = 0.7293 being the share of a smoothstep's unit over which it rises from 5 % to
  95 %: a dither of whole cells, each keeping one form's cooked families, with the probability of the
  other form rising as the score's magnitude falls to zero and reaching one half on the boundary. A
  band, a noise weight or a gradient of zero is the score's sign: **`band_m` 0 places G137's forms to
  the bit** (`determinism_tests.cpp` pins it against this row's first commit, 61d3ced2).
- *Measured.* Over twelve worlds' boundaries on a level, dry, open meadow, each patch at its distance
  along the line through it down the score's gradient (found by bisection on the score, not the band's
  own estimate), the default band comes out at 3.04 m for tall against short and 3.02 m for tussock
  against sod; a band of zero at 0.225 m, within the 0.25 m bin (the forms tests hold the band to a
  fifth either side and the line under half a metre).
- **Where a site field draws the boundary** (G139, 2026-11-10; [grounding](../experiments/meadow-community.md#where-a-site-field-draws-the-boundary-g139)).
  Where a wet margin or a slope through the thresholds moves the score as well, the score's true
  gradient is the noise's plus the field's, and with the noise's alone the band narrowed by their
  ratio, to a line where the field drew the boundary. The band now reads the whole: the fields' part
  of each score (`wet_tall · wetness + steep_tall · steepness`, and the tussock's) is taken again one
  cell along x and one along z from the site (`cell_site` in `sward_placement.cpp`), and its forward
  differences are added to the noise's analytic gradient as vectors. `sward_site_form` reads a
  gradient in the noise's units, so the whole is handed to it divided by `2 |noise|`; with no field
  gradient the noise's goes as it did (a flat tile's forms are G138's to the bit). Measured on a
  valley floor whose slope draws the boundary (noise weight 0.02, six worlds): 2.95 m for a band of
  3 m, against about 0.1 m by G138's rule. It costs two more site samples a cell. Not taken: the
  shade layer's gradient (the paint would be sampled round every cell), and a `noise` of exactly 0,
  where `sward_site_form` multiplies the band by zero and a line remains.
- *Cost.* Per cell: the two noises' derivatives (two eases' slopes, four lerps, two square roots), two
  hashes for the draws, and per axis one multiply-divide and a smoothstep; nothing allocated. One 64 m
  tile of 4,096 cells, `msvc-release`, 41 placements a run, three runs alternating with the commit
  before: 1.54–2.21 ms (median 2.17–2.86) before, 1.70–1.85 ms (median 2.51–2.63) after, on a machine
  at 62–91 % CPU from other agents' builds, so the pair is an upper bound: about 0.2 ms a tile, 40 ns
  a cell, at activation and never per frame.

**The meadow's plants** are the community's since G140 ([The meadow community](#the-meadow-community-g140),
below); G137's `forbs` (one list of meshes in a fixed `forb_share` of the cells) is refused by name.
A plant stands within 0.35 of a cell a side of its patch's moved centre (inside the circle the patch
cleared earlier footprints by), asked of the exclusion at its own point, upright, turned by its own
stream, its ID the cell's with the top bit set (so an entry with a community is refused past a 31-bit
cell space). Since G167 a plant is a drift of the species' herbs posed as a field (`meadow`, below:
"The meadow at whole density"), so no plant runs the pose table and `forb_tile_cap` (4,096 drifts)
is a budget lever; plants stand in representation 0 (the near ring) and, as far forms, in
representation 1 (below). Until G167 the herb's motion kind was `parts`, and the v36 measurement
(grass-sward.md) of 1,024 such plants cost the deformed-vertex pool 0.08–0.18 ms more at 1080p.
**Capability contract.** Flora remains optional. It adds only a dependency on the nonoptional
`scene_gen` registry and `Ground::masks`; no renderer pass depends on flora. Ground forwarding
exposes existing W72 data. Baking uses the flora baker and geometry's authored-level DAG/form
cut. There is no per-frame solver state or tick; placement work occurs at tile activation.

**Tests.** `tools/dev.ps1 test -Filter flora` includes source dimensions, bounded roots and
finite foliage overhang, budgets, shared shoot roots, clipped widths/heights, variable grazing
cuts, motion parents, section-41 roundtrips, eight-variant geometry/attribute/cutoff determinism,
palette/ID/ring placement and independent four-view LOD coverage. Renderer tests check the
parentless blade contact contract and recovery. The v4 32-patch result (up to 20.67% card error)
is historical; v5 changes the geometry and fits coverage, so its new measurements are recorded
in the [grounding page](../experiments/grass-sward.md). Author handover runs affected Windows
tests and the matching Linux container. G90 stays in progress until visual, streaming, motion
and release pair/shadow budgets are accepted.
**Not yet.** Seasonal phenology and seed-head geometry; measured patch sky AO and calibrated
thickness/colour; sparse-family card coverage; exact per-texel density conservation;
a density per area of slope (G301 keeps the plan's, so a bank holds cos a of it); tussock spacing and base height from a field measurement (authored today);
the band where the shade layer draws the boundary, and where the noise's weight is exactly 0
(`sward_site_form` would take the score's gradient itself), and a band width from a measured
tall-to-short boundary rather than the height mosaic's scale;
a merged far mesh a tile in place of far forms as instances (the `field`-kind meadow plant that
lifted the 256-plant cap is G167's, below); more than one drift a cell, so the species' covers sum
past one as a meadow's do; the
species' leaf and flower sets (roles: a buttercup's and a marigold's yellow cup, a clover's magenta
head, a cranesbill's violet saucer, a daisy's white ray, an umbel's white, a sedge's and a rush's
leaf, a bilberry's leaf), grazing and soil as niche axes, per-species tolerances fitted to plot data,
and the ground's image and far colour by wetness within one layer (G168); zero-footprint
host support; field sway, persistent contact/recovery fields and caster policy on the engine side; far-ground wind sheen. The
current-main shadow stand-in is CSM with a short shadow distance, never claimed as final policy.
The sward's own shadow under the rays has two candidates behind switches that are off, and a plan
(G249, [grass shadows](../experiments/grass-shadows-g249.md); renderer.md, "The caster policy").

### The meadow community (G140)

**A meadow is a community, not one forb** ([grounding](../experiments/meadow-community.md); the
forest proof of concept's solver needs §2.3 items 1 and 6, §3.2). `include/domain/flora/meadow.h` is
the rule, pure; `src/sward_placement.cpp` reads it per cell.

- **The table** (`meadow_species()`): ten forbs, a sedge, a rush and a dwarf shrub of a montane hay
  meadow along a moisture gradient (MG3's mesic sward and shade edge, MG8's wet margin, the dry
  slope), each with its Ellenberg moisture F and light L as recalibrated for Britain (Hill et al.
  1999, read) for its optimum, a Domin class's midpoint for its greatest cover (chosen from the
  communities' constancy), and a height, heads and a flower colour (chosen) for its stand-in recipe.
  The grounding page has the table and marks every number.
- **The niche** (`meadow_niche`): the cell's site (`Context::site_mm`, G144) and the paint's wet band
  and shade layer become F and L. F is `moisture_base` (5) less `heat_dry` (2) a unit of heat load
  over level ground's, less `slope_dry` (2) a unit of slope, plus `hollow_wet` (20) a 1/m of
  concavity, held to 1..9, then lifted towards the wet margin's 9 on a smoothstep within
  `wet_reach_m` (10 m) of a channel's bank or a water body's outline, or by the paint's wet band. L is
  `light_open` (7.5) falling to `light_shade` (5) with the shade layer's weight. `MeadowRule` in the
  entry (`meadow`) holds the seven numbers.
- **The covers** (`meadow_cover`): each species' greatest cover times a Gaussian on F (tolerance 1)
  and L (1.5) about its optimum (ter Braak and Looman 1986), cut to 0 past three tolerances, quantized
  to 1/65536, and where the sum passes one scaled down in integers, so it never does. The exponential
  is `det::exp`: a cover is the same bits on every toolchain.
- **A plant a cell** (`community`, 1..16 `MeadowSpecies`, a table name and a mesh path each): every
  cell that drew a patch in the near ring draws one plant, stream 4 of its hash's top 16 bits against
  the covers' running sum, so a species stands in its cover's share of the cells and a cell past the
  sum is grass alone; the plant is placed as G137's forbs were (above), its mesh the species'. On a
  level, dry, open meadow red clover's cover is 0.170 and it stands in 697 cells of 4,096 (the test
  holds the count to 100). The tile's cap (`forb_tile_cap`, 256) then keeps the lowest-ranked of all
  species alike, so the cap thins the community without changing its proportions.
- **The stature rule reads the same F** (above, "Growth forms by site"), so the tussock stands where the
  rushes and the marsh marigold do.
- **The stand-in meshes** (`meadow_herb`): each species' herb recipe from the table — its height, its
  heads at their flat colour, petal cards a head; a sedge, a rush or a dwarf shrub a herb of leaves
  alone — 48 to 498 triangles, 2,874 for the thirteen. A member that names no `mesh` stands as its
  stand-in: `open` writes the recipe as `<ddc>/meadow/<species>-near-<hash>.flora.json` (the
  host's derived-data root, else the repository's found from the scene, else `meadow` beside the
  scene: the cliffs generator's rule), once, under its content hash, and names it, so the host builds
  it through the `flora` mesh generator and the derived-data cache when a tile first uses it. They
  are stand-ins until leaf and flower sets exist; the roles a species needs are listed under "Not
  yet". A load that keeps nothing is handed the recipe's bytes and no file is written (W459;
  [the promise](scene_gen.md#the-derived-data-root)).
- **The far form** (representation 1, the card ring): the same cell draws the same plant, and one in
  `meadow_far_thin` of a flowering species' stands (stream 12 of its hash) as its far form
  (`meadow_far_herb`, or the member's `far` mesh): a leafless stem carrying the heads of that many
  plants (40 over its heads a plant, held to 1..4), each head with at most five petal cards whose
  length grows by `sqrt(petals / 5)` so its coloured area is the near head's. A species with no
  flowers has no far form (the sward's card is its colour there). The tile's cap counts a far form as
  the plants it stands for, so at the cap both rings hold the same flowers a tile: on a capped tile,
  256 plants near and 82 far forms standing for 253. Measured over four worlds with no cap, the far
  ring's petal-card area is 34.5 m² against the near ring's 32.4 m² (+6 %; held to a tenth), at the
  same flat colours. A far form is 186 to 510 triangles for up to four plants' heads.

*Determinism and tiles.* A cell's niche, covers and draw are functions of its point and the entry, so
a plant is its cell's from any tile, any order and any ring (`meadow: a cell's plant is its cell's
from any tile order`); `meadow: the covers and a tile's community are the same bits on every
toolchain` pins the covers over a lattice of niches and two tiles' communities, taken on MSVC.

*Cost.* `meadow: what a tile's placement costs` (a 64 m tile of 1 m cells on a 20° slope under a
graded paint, about 2,100 patches; best of five, three runs, `msvc-release`, 2026-11-10 22:34, the
machine at 100 % CPU by `Win32_Processor.LoadPercentage` before and after with ten other compiler
processes running and 22 GB free, so upper bounds): the four forms with the default band
(G137-G140: a site sample a patch, two more for G139's gradient) 2.9-3.9 ms a tile near and
2.7-3.3 ms in the card ring; with the thirteen species 4.2-5.3 ms near and 3.4-5.1 ms in the card
ring, so the community costs about 1.3 ms a tile, at activation and never per frame.

*Budget.* A tile keeps at most `forb_tile_cap` (256) plants in the nearest ring, at 48 to 498
triangles each (at most 127,000 a tile, 31 a square metre at the cap), and far forms standing for
at most 256 plants in the next (82 instances on the capped test tile, at most 510 triangles each:
at most 42,000 a tile), none past it. Resident: the entry's community list (a pointer, a far mesh
index and a thinning a species) and nothing per tile; the stand-in recipes are files in the
derived-data root, a few hundred bytes each. *(G140's budget; G167, below, replaced the plant a
cell with a drift and lifted the cap.)*

### The meadow at whole density (G167)

**The first pictures had not one flower head in any view** (roadmap G166): the community stood at
256 plants a 64 m tile, 6 % of its cells, because every plant was a herb, whose motion kind is
`parts` — a run of the frame's pose table, posed on the CPU each frame. G167 gives the meadow a kind
of its own and reads a cover as what it is, the share of the ground the species' crowns cover
([grounding](../experiments/meadow-community.md#the-meadow-at-whole-density-g167)).

- **The kind** (`geometry::FloraSpecies::meadow`, motion `field`, the sedge's compliance 0.12, cast
  like the sward's: never traced, the nearest cascade at rest). A recipe of species `meadow` is a
  `MeadowPlant`: `count` plants (1..32) of one `herb` recipe on a disc of `radius_m`, each grown from
  its own seed and at its own height (`height_jitter`, 0.2), turned about its stem, its base on
  Vogel's spiral (even density, no two bases met) with a quarter-spacing jitter; the stem a tube of
  `stem_sides` × `stem_rows` (3 × 3, the coarsest that reads from a metre: a herb's own is 6 × 10).
  **Every plant is one parentless part**, its pivot its base, its length its height, every vertex
  weighted by its height over the plant's, so the field pass bends the whole plant about its base
  and a head stays on its stem ([renderer](renderer.md#the-field-kind)); no part collides and no
  structural table is written. The primitives are the herb's, every plant's of one material
  together, so a drift is two or three materials. `solve_meadow_plant` (`understory.h`) builds it,
  keyed by `k_ground_plants_version` and `k_meadow_plant_version` (2); its roles are a herb's
  (`herb/leaf`, `herb/flower`). Its leaves take a live leaf's measured albedo, the sward blade's
  (`k_sward_leaf_albedo`), not the herb's chosen green, 2.7 times as bright, which drew the first
  drifts as pale fans beside the grass.
- **A cover becomes a count.** A species' plant has a crown of radius `crown_m` (the table's,
  chosen; 6 to 20 cm), so its plants stand `1 / (π crown²)` a square metre where it grows. A cell the
  species holds is a **drift** of `meadow_drift_count` plants, `round(cell² / (π crown²))` held to
  1..`k_meadow_drift_max` (8), on a disc of `crown · sqrt(count)`, and the cell draws it with
  probability `cover · cell² / (count · π crown²)` (`meadow_drift_scale`, `meadow_drift_odds`, in
  1/65536, the sum scaled down in integers past one): so the species still covers its cover's share
  of the ground, at its own crown's density there. **The trade:** a cell holds one drift, so where
  the odds sum past one (most of a mesic meadow) every cell holds a drift and the species keep their
  proportions but not their whole covers; and the count is held to 8 a drift for the triangles.
- **In flower where the season has them.** Each forb carries its flowering months (`bloom_from`,
  `bloom_to`, the British flora's, read on the grounding page), and `MeadowRule::day_of_year`
  (default 182, the first of July; a scene with a sky names its own) says which: a forb out of bloom
  (`meadow_in_bloom`) stands as its leafy shoot with no heads, and has no far form. A near drift's
  heads keep at most `k_meadow_drift_petals` (8) cards a head with the coloured area kept
  (`head_of_area`: longer cards, and past the herb's 8 cm more of them).
- **The far form** (representation 1) is a field too: one far herb (`meadow_far_drift`) standing
  for `meadow_far_thin` cells' drifts, its heads carrying the coloured area of all their plants.
- **The cap** (`forb_tile_cap`, now counting drifts) defaults to 4,096, every cell of a 64 m tile of
  1 m cells: a budget lever, no longer the pose table's limit.

*Budget and cost.* The measured triangles a drift, instances and triangles a tile, and the frame's
GPU time along the community scene's camera path before and after, with the machine's state, are on
the grounding page ("The meadow at whole density"). Resident: one more `u32` a species (the drift's
odds factor); nothing per tile.

*Determinism.* The odds are integers from the covers (`det::exp`) and a factor computed once at
`open` from the table; the drift's places are splitmix64 streams and the deterministic sines; no
C library call decides a plant. The pins of `meadow: the covers and a tile's community are the same
bits on every toolchain` moved with this row (the draw is the drift's odds now) and were re-taken.

### The ground under the sward (G141)

**The bake over a floor** ([grounding](../experiments/grass-sward.md#the-floor-under-a-sward-g141-2026-11-10)).
`bake_sward_ground_over` (`sward.h`) composes the sward's top view (`bake_sward_ground`, 16 samples
a texel, wrapped at the cell's edges, G257) over a floor at 256 px a cell, and `engine-content flora … --sward-assets` writes it in
place of the old blade lines on one flat green at roughness 0.70. Per texel, with `c` the bake's
cover of the texel: colour, roughness, normal and height are the floor's where `c` is 0, the blade's
where it is 1, and weighed by `c` between. The drawn swards cover 2 to 6 % of the ground from
straight above, so what a person sees between crowns is this floor.

- *The floor* is three parts, a share each (`SwardFloorMix`): an underlay of moss and soil from two
  octaves of wrapped value noise (8 and 2.5 cm), split at the moss share's quantile (so the shares
  are exact) with a soft edge, moss rising in cushions up to 8 mm; over it the thatch as dead leaf
  fragments 3 to 9 cm long and 1 to 4 mm wide at random turns, each its own tone, as many as a
  Poisson cover of the thatch's share asks (`N = −ln(1 − s) A / (L w)`, 3,300 a square metre at a
  share of a half), stacked. The floor's normal comes from its height's central differences; the
  image tiles at the cell. Where a material pack has a `ground/thatch`, `ground/moss` or
  `ground/soil` role, that part samples the role's base colour and roughness images instead (none
  exist yet; the cook says `procedural` in `provenance.json` for each). A first layout, a 3 cm
  Worley mosaic, read as camouflage polygons and was dropped.- *By form* (`sward_floor_mix`, `sward_default_floor`): a tussock stands in thatch and soil, a sod
  on a closed mat of thatch and moss; wet and shaded ground move share to moss. The bake takes the
  form from `--sward-form`, else from the recipe (`sward_recipe_form`: a tussock where it has a
  crown spacing, tall where its leaves' grown length is 0.2 m or more). `sward_site_floor` gives a
  site's floor from the stature rule's own inputs, calling `sward_site_form` unchanged — the hook a
  per-cell ground would read; the scene's ground layer today is one bake per scene, so a field of
  mixed forms takes the floor of the family the cook was told (see "Not yet").
- *Same bytes everywhere*: hashes, products, sums, divisions, square roots, a sort of the noise for its
  quantile, and the engine's own `det::exp`, `det::log`, `det::sin` and `det::cos`; no C library call
  decides a texel. `sward_tests.cpp` pins the four
  images' hash and the far colour for the short-tussock recipe, taken on MSVC. The old bake was not pinned.

**Near and far.** The drawn swards carry 1 to 2 % of a measured sward's leaf area, so the ground
stands in for the leaves the engine does not draw, near and far (the coordinator's correction,
2026-11-10: the first version matched the far colour to the sparse drawn sward and turned the far
meadow olive-brown beside reel r01). Each form has a canopy leaf area index (`canopy_lai`, 1.5 to 4)
and a share of standing dead leaf (`standing_dead`, 0.03 to 0.25).

- *Near*, the image: the floor in the whole canopy's shade, `exp(−0.5 · canopy LAI)` floored at
  0.25; over it **the undrawn live leaves**, fragments at the profile's leaf width and half its
  grown length, whose cover from straight above is the gap law for the leaf area not drawn,
  `1 − exp(−0.5 (canopy LAI − drawn LAI))` (0.52 for the short tussock, 0.63 for the short sod), each
  at a depth in that leaf area and darker by `exp(−0.5 L)` above it, the deepest painted first, at
  the blade's roughness and raised in the height map by its depth; over those the drawn blades' top
  view. A sod's ground comes out mostly green, a tussock's keeps its litter gaps. A leaf is filtered
  by the overlap of its width with a texel's, so a leaf thinner than a texel keeps its area and the
  cover follows the law (the tests hold it within 0.03). The image is opaque.
- *Far*, the layer's `far_color` ([renderer](renderer.md#a-layers-far-colour)): the real canopy at
  10° of elevation (`k_sward_far_elevation_deg`), whose cover `1 − exp(−0.5 · canopy LAI / sin 10°)`
  is above 0.999 for every form, so the far colour is the canopy's: a green grass canopy's visible
  albedo with the form's standing dead (`k_sward_canopy_albedo`, `k_sward_dead_canopy_albedo`).
  The blade's own material is a live leaf's albedo (`k_sward_leaf_albedo`, `k_sward_version` 8).

The terrain fades the image's detail to `far_color` over the scene's `detail_near_m`..`detail_far_m`,
which `tools/sward-cook.ps1` sets to the sward's reach (`-DetailNearM 27`, where the near blades'
hand-off band ends, `-DetailFarM 64`, where the meadow's cards end), and it writes the bake's far
colour into the scene's sward layer. `provenance.json` records the form, the shares, the canopy leaf
area and standing dead, the transmission, the covers (drawn from above, live target and achieved,
canopy along the view) and the near mean and far colour, and (G255) the canopy's cover from straight
above that the drawn cover falls short of, `target_cover_from_above`, with the drawn leaves a square
metre that would reach it, `blades_m2_for_target_cover` ([the measure](../experiments/grass-kinds.md#the-measure)). The far colour is the real canopy's and not
the drawn one's, so where the near sward is drawn sparse the hand-off from the drawn near to the far
colour shows: that mismatch is measured and reported (grass-sward.md), not bent away.
**Not yet.** A per-cell ground that follows the stature rule's form across a mixed field (a mask
layer per form, or the sward placement writing the ground it stands on); photographed floor parts
(the pack roles above); a floor by wetness within one layer (a recipe's is one, G168); a far colour that follows the view's elevation
rather than one stated 10°; more blades a tuft at every rung's triangles (G141's stage 4, measured and
designed in the grounding page, not built: the blades are already the species' width, and their
number is 2 to 5 % of a measured sward's leaves).

## Shared growth rules and named species (G85)

The named profiles `maple`, `oak`, `elm`, `walnut`, `beech`, `ash`, `pine`, `spruce`, `cedar` and
`juniper` use a common `tree` parameter block. The older `date_palm`, `broadleaf`, `conifer`,
`birch`, `willow`, `orchard` and `ancient` names and parameter blocks remain valid. The first six
new profiles share the pipe-model broadleaf crown; pine and spruce share whorled shoots; cedar
and juniper use the same evergreen scaffold with staggered branch stations and scale sprays.
`src/species.cpp` owns the profile table, not ten independent mesh generators.

```json
{"species":"maple","tree":{"seed":17,"height_m":18}}
```

`Tree.height_m` and `trunk_radius_m` default to 0 (the profile's reference height and its
height/diameter allometry); `crown_base` defaults to -1 (the profile's), and `crown_scale` to 1.
Height is .35–60 m when explicit, radius .003–2 m, crown base 0.1–0.8 and crown scale 0.5–1.5.
The resolved family parameters must also pass their range checks: a combination whose derived
radius or crown exceeds that family's limits is refused with the field named, not silently
clamped. Explicit triangle budgets are 8,000–2,000,000. Omission or zero selects the species'
source budget from the shared geometry catalogue (G86, foliage ceilings revised in G87): maple
200,000; oak and ash 400,000; elm and walnut 1,000,000; beech 900,000; pine and spruce 60,000;
cedar 80,000; juniper 30,000.
These provisional, owner-tunable budgets retain individual leaves on the reference trees;
a million or more is an explicit allowance for a particularly large tree. The runtime cluster cut and baked chain
choose the rendered detail. An explicitly small source budget can still reach the existing coarse,
merged-card fallback; it is a quality trade, not a new botanical leaf size. `card_bake_px` and `impostor_px` have the broadleaf
fields' meanings, and since G120 the evergreen profiles bake theirs from them too ([the conifer's chain](#the-conifers-chain-g120)). Canonical JSON and cache
identity include only the active `tree` block, species name and materials.

Maple and ash grow opposite, decussate lateral pairs; elm's ascending scaffolds carry spreading,
drooping fine growth; beech carries a low layered crown. Walnut's terminal sprays represent a
compound rachis with eight leaflet pairs, ash's three pairs and a terminal leaflet; their cards are leaflets, not enlarged
simple leaves. Pine concentrates foliage towards erect branch ends in a broader crown. Cedar
means western redcedar (*Thuja plicata*), with fluted bases and flat sprays; juniper means eastern
redcedar (*Juniperus virginiana*), with denser irregular scale foliage. These are representative
habits, not every species within each genus. Their source observations and the chosen, unmeasured
visual parameters are separated in [shared growth rules](../experiments/tree-growth-rules.md).

The [G86 profile audit](../experiments/tree-profile-audit.md) gives every profile's current values,
source comparisons and remaining unmeasured controls. Species names, default profile budgets and
motion compliance live in `geometry/flora_species.h`; `species.cpp` refers to IDs. The renderer
rejects unknown motion species, and compile-time checks reject missing profile or motion coverage.
Legacy families retain their schema budgets. The catalogue stays available with flora disabled.

Named profiles use their own green wood strength/density for a first-order scaffold self-weight
limit, independent of triangle budget. It caps broadleaf scaffold and evergreen primary branch
length before fine shoots grow; it does not replace the ancient's recursive load model or account
for snow, wind, dwelling loads or total recursive crown mass. LAI belongs to each broadleaf profile
(currently the retained 4.5 target); evergreen coverage uses cohorts and sprays. Pine and spruce
use 0.45 m whole-shoot cards; these are not individual needles.

G86 raises willow's default sprays from 210 to 784 (7 limbs, 7 branches, 16 curtains), with a
30-degree spray lift. The existing ladder keeps its 60,000 source budget; explicit branch and
curtain counts stay explicit. Leaf length is unchanged; a narrow willow atlas remains a material
refinement. Ancient named segment joins now start inside their parent's end and smoothly recover
their centre and radius. This removes exposed flared rims without changing structural axes,
platform anchors, triangle counts or the wide canopy. It is an overlapping join, not a watertight
union. Solver cache version 8 invalidates previous builds, including the following maple correction.

Maple selects the shared `opposite_simple` leaf placement rule. Unmerged crowns retain all woody
orders through the terminal twig, with individual rectangular leaf quads whose image carries the stalk.
Each pair shares a node; successive pairs turn around the twig, with seeded station, blade-size
and orientation variation. The complete image maps once to each rectangle, bottom-centre stalk
at the attachment, preserving the maple lobes instead of squeezing them along a connected strip.
G86 retained the 0.10 m card and 0.08 m width; G91 below revises emitted dimensions.
Node spacing limits leaf pairs
to the available twig length, so the realised LAI can be below the 4.5 target. The report records
that realised area. All terminal wood is counted before choosing the source budget;
an insufficient budget places real-sized blades on retained higher-order shoots. The default
200,000 budget is unchanged. G87 extends independent leaves to oak, elm and beech with alternate
nodes, birch when its source budget holds the full foliage, willow's hanging shoots, and the
spreading/mixed ancient crowns. Ash and walnut carry separate green rachises with independent
leaflets; their opaque rachis primitive is material 2, between the bark and leaf primitives.
`leaf_triangles` includes rachises, while `leaf_cards` and leaf area count the blades alone.
Willow's curtain stems share the existing motion parts and remain non-colliding; their rows are
reduced before leaves and omitted only on the smallest budgets. Geometry and material expectations,
source ranges and authored variation are recorded in the [profile audit](../experiments/tree-profile-audit.md#maple-terminal-shoot-correction).

All branching tree families now use the kit's supported wood surface: an asymmetric branch
collar fading over the base, root flare, low-frequency fluting, gravity-oriented oval branch
sections and seeded local swellings. The ring topology and triangle count are unchanged; the
surface and its derivative normals are sampled at the selected detail. The core axis, part IDs,
weights and structural radii are unchanged by the relief. This is overlapping supported geometry,
not a watertight union or a mechanical failure solver. Fine fissures and scars still need materials.
Straight structural parts bypass the relief to preserve the exact platform-anchor envelope.

The natural ancient habit defaults retain their limb counts, bands and fork levels. Explicit limb
counts now accept 2–24 and the highest limb up to 0.85 of height, allowing a denser authored fantasy
crown without changing every natural tree's silhouette.
All habits reserve shorter straight platform runs by default, then fork and
curve; an explicitly requested `limb_run_m` remains a straight run. Renewed shoots occupy short
automatic runs and more of the inner limbs; on an explicitly reserved run the upright stays at
the trunk-side crotch, leaving the walking span clear. Their wood-equivalent load is included in the mechanical
cap. Leaves retain their size. A previously authored 20 m straight run remains that request;
use a shorter run in a revised dwelling recipe and recheck its platform positions. Solver version
6 invalidates old cached geometry. Revalidate ancient platform anchors even when retaining an
old recipe: the additional crown load can shorten an explicitly requested run, and the renewed
branches change the structural table. The renderer assigns new names their growth family's wind
stiffness, so they retain motion rather than falling through to an unknown species.

Tests in `growth_rules_tests.cpp` cover all ten profiles, repeatability, distinct geometry, valid
motion, budget-invariant skeletons, canonical round trips, invalid input, wood relief and exact
straight sections. Existing tests continue to cover the pipe rule, LAI, all three ancient habits,
village recipes, mechanical caps, hollows and structural anchors.

**Purpose.** The engine's tree solver: a species' parameters and a seed in, a mesh out, the same
bytes every time and on every toolchain. Vegetation in this engine comes from a solver and not from
modelled assets or image-to-3D, which is the owner's direction for it (plan 05 §5.15, "trees under
wind") and what E10 measured: a generated mesh loses its detail past a person's size
([e10](../experiments/e10-generated-props.md)), and a tree is several times that. The first species
is the **date palm** (`flora::solve_palm`, `engine.flora.Palm`), because Desert Survival's oases
need palms before anything else (plan 13 §13.1, "Oases"); after it come a **broadleaf** and a
**conifer** (`flora::solve_broadleaf`, `solve_conifer`; [the branching species](#the-branching-species)),
because the next game is a fantasy RPG that needs forests; then a **birch**, a weeping **willow**
and an **orchard tree** for the forest's variety, and the **megaflora** — an ancient tree 40 to
150 m tall whose trunk and major limbs are metres thick, for elven villages built in and between
trees ([megaflora](#megaflora)). Every species emits, beside its mesh, the **motion contract** a
sway stage will read ([motion attributes](#motion-attributes)), and the second batch the
**structural table** a structure solver anchors to ([the structural table](#the-structural-table)). It does
not place what it makes (a scene's instances do, and a scatter layer will — roadmap G55) or move it
in the wind (S66). Its parts sample tiled PBR sets — a recipe's own, or a material pack's default
for the part's role — through [materials](materials.md) ([below](#materials)).

**Why this shape.** A solver's output is a mesh like any other, so it reuses everything a glTF goes
through rather than growing a path of its own: an `assets::MeshData` into `geometry::build_cluster_lod`
for the LOD DAG, the `.clusters` container, and the derived-data cache keyed by content. The solver
is a pure function in the domain layer with no io — its callers read the file and hand over the
text — so the content build, the renderer's scene reader and a test all call the same code.

## The date palm

`engine.flora.Palm` (`schemas/flora.schema`) is every parameter the solver reads; the defaults make
a 9 m palm. A parameter out of its range is refused with its name (`palm_in_range`).

| Field | Range | Default | What it is |
|---|---|---|---|
| `seed` | any u64 | 1 | everything left to chance: the lean's azimuth, each ring's twist, each frond's turn and spread |
| `height_m` | 1–30 m | 9 | the trunk's apex above its base, where the fronds spring |
| `trunk_base_radius_m` | 0.05–1 m | 0.24 | the radius at the ground, at a scar ring's lip |
| `trunk_top_radius_m` | 0.03 m – base | 0.18 | the radius where the leaf sheaths begin; they swell it 40% by the apex |
| `lean_deg` | 0–40° | 7 | how far from vertical the trunk leaves the ground |
| `curve` | 0–1 | 0.5 | how much of the lean the spine takes back by the apex (1: vertical again) |
| `ring_spacing_m` | 0.04–1 m | 0.11 | one leaf-scar ring every this many metres |
| `ring_depth_m` | 0 – min(0.1 m, top radius / 4) | 0.014 | how deep a scar cuts below the radius |
| `frond_count` | 1–64 | 26 | green fronds in the crown |
| `frond_length_m` | 0.5–8 m | 3.8 | a green frond's rachis |
| `frond_droop` | 0–1 | 0.45 | how far a rachis curves down (1: its tip 100° further from vertical than its base) |
| `frond_spread_deg` | 5–120° | 75 | the crown's cone: the outermost frond's angle from vertical at the apex |
| `leaflet_count` | 2–160 | 64 | leaflets on each side of a frond |
| `leaflet_width_m` | 0.005–0.12 m | 0.04 | a leaflet's base, never wider than the gap between two |
| `leaflet_angle_deg` | 10–85° | 38 | a leaflet's angle to the rachis, towards the tip |
| `dead_skirt_fronds` | 0–64 | 10 | dead brown fronds hanging below the crown |
| `triangle_budget` | 2,000–2,000,000 | 60,000 | the most triangles the mesh may have ([the budget](#the-budget)) |

### The budget

**Every species' ladder changes a tree's detail and never its structure** (the owner, 2026-10-20):
graphics presets pick rungs and gameplay must not change with them, so on every rung the parts,
their pivots, directions, lengths and parents, the load-bearing flags and the structural table are
the same bytes, and a rung drops only rows, sides, cards and folded wood ([the budget of a
crown](#the-budget-of-a-crown)).

The solver counts the triangles a plan makes before it builds anything (the count is exact: the
test holds `PalmReport::triangles` to the index buffer), builds the full detail when it fits
`triangle_budget`, and otherwise walks down a fixed ladder one rung at a time until it does:

1. detail that does not change the outline — leaflets of two segments, scar rings of two rows,
   leaflets of one segment (a single triangle each), the collar's boots as wedges of three sides;
2. then the trunk's and the rachis's cross-sections — 12 segments round the trunk, a ribbon
   rachis instead of a keeled trough, two petiole rows, 8 segments, one row a ring;
3. then fewer, wider leaflets, halved repeatedly with their width doubled so a frond keeps its
   leaf area (a frond of half the leaflets twice as wide reads as the same frond from a distance);
4. then every other persistent base, down to eight; rings merged two by two; six segments round
   the trunk; and last the collar itself — the fronds' sheaths, then the persistent bases.

The fronds themselves are never dropped: the crown's outline is what a palm is recognized by, and
the motion contract's parts are the same on every rung. A budget that cannot hold even the bottom
rung is refused with the count it would need; inside the documented ranges that does not happen
(the test builds everything at its most expensive on 2,000: 1,370 triangles after 32 rungs). The
default palm is 55,312 triangles at full detail — trunk 11,920 (93 rings), collar 1,200 (36 sheaths
and 64 persistent bases), crown 30,472, skirt 11,720 — under its 60,000; on 40,000 it is 30,928
(one-segment leaflets), on 20,000 19,560 (and 12 segments, two rows a ring), and on 2,000, 1,516
(one leaflet a side, eight persistent bases, the rings merged in pairs).

### The trunk

A tapered generalized cylinder swept along a spine. The spine leans towards an azimuth drawn from
the seed, and its angle from vertical falls linearly with arc length, from `lean_deg` at the ground
to `(1 - curve)` of it at the apex: that has a closed form (the height after an arc *s* is
(sin *a* − sin(*a* − *bs*)) / *b*), so the arc length that puts the apex at exactly `height_m` is
solved for, not searched. The radius tapers linearly from `trunk_base_radius_m` at the ground to
`trunk_top_radius_m` where the leaf sheaths begin ([the crown](#the-crown-one-spiral-by-age)), and
above that the sheaths swell it smoothly to 1.4 times the top radius at the apex. The **leaf-scar
rings** are a radial profile along the spine: each ring is a leaf base's boot, the wall stepping in
sharply at the scar and swelling back out to the boot's lip, drawn with four rows a ring (two or one
when the budget asks). The lip is where the radius is the one asked for. The rings are
`ring_spacing_m` apart up to the collar and then **tighten** towards the apex, to 0.4 of the spacing
at the top, as a stem's internodes shorten where it is still growing — the scars run up into the
collar instead of stopping under it. Each ring turns a few degrees against the one below it, from
the seed, interpolated through the ring so the wall never shears — what makes the scars read as
grown rather than lathed. The apex is closed by a low dome, hidden inside the youngest fronds'
bases. One UV island **in metres**: *u* once round at the mean radius with one seam column, *v* the
arc up the trunk, so a tiled bark set repeats every `tile_m` both ways and is not stretched; the
dome is a disc of its own at its own size, a hand's width below the wall's island
([materials](#materials)). Under the foot ring the wall goes on below the ground as the
[skirt](#the-trunks-skirt) every tree has (G201), so a palm on a slope shows no gap under its trunk.

### The crown: one spiral by age

**What a date palm's top is.** The owner's note on the first palms was that the tops of the trunks
looked wrong: they ended in a bare cone with the fronds stuck on it. A real *Phoenix dactylifera*
has no bare top. Its leaves come from the apex one at a time — a new one every few weeks — on a
spiral, each turned close to the golden angle (137.5°) from the last and a short internode below it,
so a leaf's place on the stem *is* its age; the leaf bases clasp the stem in fibrous sheaths, which
is why the crown's head is wider than the trunk under it; the youngest leaf (the spear) stands
nearly upright at the centre, still folded, and each older leaf leaves the stem further from
vertical and arches further, until the oldest green ones stand out flat and droop; the dead leaves
hang below them from the same spiral; and below those, the bases of the leaves that were cut or
fell persist for years as a dense collar of stubs before they weather off into the scar rings of the
bare trunk. (Written references on the species' morphology; no imagery was copied.)

**The solver's model**, every number chosen for that picture, the budget and the harness:

| Quantity | Value | Why |
|---|---|---|
| divergence between successive leaves | the golden angle, 137.5° | the palm's phyllotaxis; it fills the circle evenly at any count |
| internode (stem between two green leaves) | 2 top radii ÷ `frond_count`, at least 1.5 cm | the green fronds' bases span about two trunk radii (0.39 m on the default, at the 1.5 cm floor), the depth of a crown of sheaths; a model frond stands for several real leaves, so the spacing is a modelling unit |
| dead fronds' spacing | a quarter of a frond's length over the dead fronds, never less than the internode | the skirt hangs from a band below the green crown, as the first palms' did |
| a short palm | the whole spiral scaled into the top half of the stem | a 1 m palm keeps a trunk |
| leaf *k*'s base | its place on the spiral, at 0.55 of the stem's radius there (0.8 for a dead frond) | one spiral for green fronds (*k* < `frond_count`), dead fronds next, persistent bases after them |
| a green frond's angle from the axis | `frond_spread_deg` × √age, ±6% from the seed | leaf inclination rises fastest just after a leaf opens and then levels off; √ also fills the crown's cone evenly by area |
| its droop and length | `frond_droop` × 100° × (0.5 + 0.5 × age); `frond_length_m` × (0.8 + 0.2 × age), ±5% | the young are shorter and barely curve, the old arch and droop |
| the spear (the youngest 8%) | leaflets closed by up to a quarter of their angle and up to 12° more upright out of the rachis's plane | an unfolding leaf is a closing fan; kept slight because a closed leaflet is thin geometry the coarse cut loses |
| the sheaths' swelling | the stem's radius × (1 + 0.4 smoothstep) from the lowest dead frond's base to the apex | the head of clasping sheaths, wider than the trunk |
| a boot at every frond's base | the sheath the petiole leaves from, snug to the stem at the apex (20° from the axis) and opening with age to the persistent bases' 50° | the crown's head reads as leaf bases, not as a bare column |
| persistent bases | six top radii of the spiral below the dead fronds, at the internode, at most 64 (64 on the default) | the collar that turns into the bare trunk's scars |
| a base's shape | a tapered box 0.9 × 0.3 top radii across, 0.8 top radii out of the wall (±15%), 50° from the axis (±15%), cut square | a petiole's boot cut a hand's width from the stem, pointing up and out |

The collar is its own primitive in the trunk's material, built with cones (one-sided like the
wall), so the wall stays one closed column; each base is a tube whose open end is inside the trunk,
one UV chart every base shares beside the trunk's, and a small island for its cut face. Its vertices
belong to the trunk's motion part.

**The fronds.** A frond's **rachis** is a curve whose angle from the axis grows with the square of
its arc length — by its droop at the tip — so a frond rises, arches and droops; its cross-section is
a trough (two edges and a keel below, a ribbon when the budget asks), a petiole's width at the base
and millimetres at the tip. Below the first leaflet is a bare petiole (22% of the rachis). On each
side, `leaflet_count` **leaflets** stand on the rachis's own edge vertices — each a strip from two
base corners, out at `leaflet_angle_deg` towards the tip and 28° up out of the rachis's plane (a
date palm's fronds are V-shaped in section), tapering to a point and sagging a little; longest a
little past the middle of the frond and at most a ninth of its length.
**Why a frond is one connected surface.** The LOD builder can only collapse what is connected: a
leaflet made as a loose strip keeps its last triangle at every level, and a crown of a few thousand
of them does not coarsen at all. Standing every leaflet on the rachis's edge makes a frond one
surface whose leaflets collapse into the rachis and whose rachis then collapses along itself.
Every triangle is wound to face the frond's upper side, so the area-weighted normals the crown gets
are a surface's and not a cancellation.

**Why leaflets are geometry and the crown is two-sided.** Alpha-tested cards are roadmap R65 and
open, so a leaflet is triangles, seen from both faces: the crown's material is `double_sided`, and
`build_flora_container` builds that primitive's clusters with `normal_cones = false` and the
trunk's with cones on — two primitives, two cone settings, one mesh (geometry.md, "Normal cones").
The resolve turns a shading normal that ended up behind the surface to the camera's side, which is
what makes one sheet of triangles read from below as well as above.

`dead_skirt_fronds` **dead fronds** hang below the crown in tan, from their places on the spiral —
a band a quarter of a frond deep below the green fronds, each from its sheath — pointing down at
120°–145° from the axis and bending 40° further, their leaflets folded in (75% of the angle, 5°
down out of the plane) and sagging more.

**The UV layout.** One island a frond: *u* along the rachis and *v* across it, both in the frond's
own length, so the chart is the frond laid flat — rachis down the middle and the leaflets at their
angle either side, never overlapping each other — and every frond shares the same chart, so one
frond texture serves them all. The trunk is one strip and its cap a disc beside it.

## Motion attributes

Every species' solver emits, beside its mesh, what a deform stage needs to sway the tree through
the deformed-vertex pool — wind in the crown, a slight bend of the trunk, fronds pushed aside by a
walker — without knowing which species it is (`include/domain/flora/motion.h`, `flora::Motion`).
The renderer's flora stage reads them since 2026-10-19 ([Motion](#motion), below); a tree whose
weights are all zero is exactly the rest pose.

**Per part**, one `geometry::ClusterFileMotionPart` (32 bytes, mesh space). A **part** is what
bends as one: the trunk, each green frond, each dead frond, and in a branching species each branch.

| Field | What it is |
|---|---|
| `pivot` | where the part meets its parent; the trunk's is its foot |
| `direction` | the unit tangent the part leaves its pivot along, at rest |
| `length` | the part's arc length, root to tip, in metres |
| `parent` | the part it hangs from; `k_motion_no_parent` for the trunk |

**Per vertex**, one `geometry::ClusterFileMotionVertex` (4 bytes) per cluster vertex:

| Field | What it is |
|---|---|
| `part` | the vertex's part, `u16` |
| `weight` | its **bend weight**, a 16-bit unorm: 0 at the part's root rising to 1 at its tip, by arc length along the part's own axis |

**The rules a deform stage can rely on.** Ids are **dense**, the trunk is 0, and a parent's id is
below its children's, so one pass over the table in order meets every parent first. The ids are
**stable across the budget ladder**: no rung drops or merges a part (the palm keeps every frond on
every rung), so one parameter set names the same parts at every budget. A vertex off the part's
axis — a leaflet, a leaf card, the far side of the trunk — carries the weight of its **station**:
the point of the axis it was built from, so a leaflet moves rigidly with the piece of rachis it
stands on and a ring of the trunk with its spine point. The pivot and direction are the part's,
reached through the id rather than repeated per vertex — 32 bytes a part instead of 24 more a
vertex. The palm's parts are the trunk (0), the green fronds 1 to `frond_count` youngest first,
then the dead fronds; every frond's parent is the trunk.

**In the container** the table is **section 35** (`motion_parts`, resident) and the per-vertex
records **section 36** (`motion_vertices`, parallel to `Vertices` and paged with it, as `Skin` is)
— two kinds because the format's rule is one fixed-size element per section ([geometry](geometry.md)).
`build_flora_container` maps each cluster vertex to the solver's vertex it was built from through
`vertex_source` (`motion_records`). Both are written only by a generator that emits them, so every
imported mesh's container is the bytes it was; the default palm's container with the two cleared
hashes to exactly what it did before they existed, and its other sections are byte for byte the
same (the test compares them section by section).

## Motion

**Trees move** (2026-10-19, roadmap S66): wind sways the crowns with a slight bend of the trunk,
and a walker who walks into a palm's crown bends its fronds aside instead of meeting a wall. Nothing
in this module changed for it — the contract above is what the renderer reads — and nothing in the
renderer names a species beyond a table of numbers: the stage is the deformed-vertex pool's
([renderer](renderer.md#the-flora-stage)), the model is `systems/renderer/flora_motion.h`, and the
collision rule is [scene_collision](scene_collision.md)'s.

**What a frame does with the contract.** Each part bends about its `pivot` by one rotation, the sum
of the wind's and the walker's; a vertex takes its part's rotation scaled by its bend weight, so the
root stays where its parent put it and the tip travels; and a child rides its parent — its frame is
the parent's frame times the parent's own bend at the weight where the child leaves it, the child's
pivot projected on the parent's axis. The CPU composes the frames parent-first each frame (the ids'
parent-first order is what makes that one pass), so the shader reads one pose per vertex whatever the
depth. Because the part, the weight and the rest position are per-vertex data every copy of a
surface point shares on every rung and every LOD level, a bent tree cannot crack.

**The wind.** Where it blows to and its strength over its record's mean come from the frame
(`FrameDesc::flora`) when it names one; else from **the scene's wind** (`Sky.wind`, or the hand
wind `renderer.wind.speed_m_s`; W136, [gfx](gfx.md#the-wind-a-scene-names)) as its gust at the
origin over 5 m/s, a land site's mean day; else from the scene's
ground's wind record at the **sky's hour** (the hour's direction and strength: the weather follows the day; [renderer](renderer.md#one-world-clock-and-the-days-length)), from
`renderer.flora.wind_deg` and `renderer.flora.wind_strength` (default 1, a mean day, towards +x)
where the ground says none. A part's steady lean is
`compliance × s × (0.6 + 0.8 g)` and its flutter `compliance × s × (0.25 + 0.35 g) × sin(2π f t +
φ)`: `s` the load the strength gives (the strength itself to a mean day, its kind's streamlining law past it, held at 42 m/s: [Motion in a storm](#motion-in-a-storm)), `g` the gust (two sines of 7.7 s and 3.2 s with phases from the
instance's seed, in [0, 1]), `f` 0.9 Hz over the square root of the part's length — a longer part
sways slower, and since its tip travels the angle times its length, farther — and `φ` the part's
own phase from its pivot in the mesh's frame and the seed, so no two fronds and no two trees swing in
step and no world position is involved. Its axis turns the part's rest direction towards where the
wind blows (a part lying along the wind flutters up and down instead). **`t` is the world clock**
(`FrameDesc::world_time_s`, since 2026-10-20, roadmap R88): the gust and the flutter run at real
speed whatever the day's length, faster or slower only with the world rate (engine-view's `,` and
`.`), and stand still at a world rate of 0. It is the number the frame index at 60 Hz gave before,
for a host at sixty frames at real time, so a replay sways as it did.

**Stiffness, per species** — radians of steady lean at a mean wind, by class of part: the trunk
(part 0), a limb (a child of the trunk; a palm's fronds), a twig (deeper), a leaf (a part the
structural table gives no wood: a spray of cards, a willow's curtain). A part the structural table
flags **load-bearing** takes a quarter of its class's (`k_flora_load_bearing`), which is what keeps
the ancient tree's limbs, which a village hangs from, nearly still — unless the table also flags it
**full sway** (`k_structural_full_sway`, A45): the broadleaf's and the conifer's trunks carry load and
keep their class's compliance, so they sway as they did before they had a table.

| Species | Trunk | Limb | Twig | Leaf |
|---|---|---|---|---|
| `date_palm` | 0.012 | 0.10 | 0.12 | 0.14 |
| `broadleaf` | 0.006 | 0.03 | 0.07 | 0.12 |
| `conifer` | 0.008 | 0.035 | 0.06 | 0.08 |
| `birch` | 0.015 | 0.05 | 0.09 | 0.14 |
| `willow` | 0.006 | 0.03 | 0.08 | 0.16 |
| `orchard` | 0.006 | 0.025 | 0.06 | 0.10 |
| `ancient` | 0.0015 | 0.008 | 0.04 | 0.10 |
| `shrub` | 0.01 | 0.07 | 0.10 | 0.14 |
| `fern` | 0.01 | 0.18 | 0.20 | 0.22 |
| `tuft` | 0.01 | 0.20 | 0.22 | 0.26 |
| herb | 0.01 | 0.16 | 0.18 | 0.20 |
| ivy | 0.0168 | 0.084 | 0.196 | 0.336 |

The `ivy` row (R95, 2026-10-26) is `parts`, with the trees' caster policy; its coefficients are
2.8 times oak's, from a published young-climber stem modulus relative to green white oak.
[The derivation and the missing Hedera dataset](../experiments/ivy-stem-mechanics.md) distinguish
the bounded analogue from a species measurement. `cover` remains `none`, with zero compliance.

At a mean wind a 6 m palm trunk's top leans 6.6 cm and its 3 m fronds' tips move 0.24 m downwind on
average over ten seconds (the renderer's test), the flutter swinging them either side of that; at
twice the mean day (10 m/s) a palm's 2.1 times that, and in a storm what [the law](#motion-in-a-storm) gives. They are chosen by eye against how a palm, an
oak and a willow move in a breeze, not measured, and the table is the one place to change them; [what a tree's size and shape would
give instead](../experiments/tree-sway-grounding.md) is worked out beside them (T148). The
understory is compliant (G75): its part 0 is a root with no geometry, a shrub's stems are
its limbs and sway like a tree's twigs, and a fern's fronds, a tuft's blades and a herb's leaves and
flowers have no wood and take the leaf class — a tuft's blade leans 0.26 rad at a mean wind, the
most of any part; a herb's stem is its limb. A part flagged `k_structural_collider` (a shrub's
stout stem) is never pushed.

**The push.** A walker's capsule (its feet, 0.3 m radius, 1.8 m tall: [apps](apps.md#walking)) is
handed to the frame. A part that is neither the trunk nor load-bearing whose rest axis comes within
the capsule's radius plus the part's own reach — its wood's radius, or an eighth of its length for a
part with none (a frond's leaflets stand out from its rachis) or one the structural table flags
**foliage** (leaves or needles ride it: the larger of the two, A45) — plus 5 cm of the capsule's axis is
turned about its pivot, away from the walker, by the angle that carries its nearest point clear, at
most 0.9 rad; the push eases in and out over 12 frame ticks (0.2 s), a smoothstep of a ramp held per
part between frames. A part's children go with it. The walker's own collision leaves those parts out
([scene_collision](scene_collision.md)), so it walks into the crown and the fronds bend away, and the
trunk still stops it.

**Determinism.** A pose is a function of the parts, the frame index (at 60 Hz), the instance's seed,
the wind and the walker's capsule, and of the push's state, which the frames before left as a
function of the same: a replay of a recorded walk draws every pose it drew (the renderer's test
replays a walk through a palm's crown to the same bytes).

### Motion in a storm

Roadmap W154 (2026-11-21; the grounding is [the wind's page](../experiments/wind.md#the-trees-in-a-storm)). Until W154 `s` was held at 2, 10 m/s: the bound the cull pads a swaying instance's spheres by was taken at that strength, so the hold is what kept culling from changing the picture, and a gust over a gale showed nothing in the trees. Now:

- **The load past a mean day follows the crown's streamlining.** A reconfiguring crown's drag grows as U^(2+E), not U², and a part's quasi-static bend is in proportion to the drag's moment, so the load is `s` to a mean day (the model's own lean, the constants set by eye for a breeze: nothing at or below 5 m/s moved) and `s^b` past it, continuous at 1 (`renderer::flora_storm_load`). `b = 2 + E` by kind (`flora_streamline_exponent`): **1.1** for a broadleaf's crown and everything taken with it (the named hardwoods, shrubs, ferns, herbs, ivy, the palm), **1.32** for a conifer's (`conifer`, `pine`, `spruce`, `cedar`, `juniper`, `fir`, `hemlock`), **4/3** for a field's blade. Each crown number is the midpoint of the two readings the wind tunnels give (the page has them), and no palm was measured: it takes the broadleaf's. The strength is held at **8.4, 42 m/s** (`k_flora_max_wind`), past which fewer than half of a storm's trees stand (Virot et al. 2016); the engine builds no failure, so past it a tree holds the pose its law gives there.
- **A part bends no further than the wind carries it** (`flora_bend_cap`): past half of its room the angle approaches the room by a tanh (continuous with its slope), never past the load's own angle, where the room is the angle from the part's rest direction to where the wind blows (the turn that leaves it streamed along the wind) and never under 45° (a part near the wind still flutters). Nothing is computed under 22.5°, so every mean-day pose is the model's own to the bit. A blade of grass is posed on the GPU from one load a frame, so its cap is on the load (`flora_field_load`): held short of 3, at which the sward's most compliant blade turns 1.2 rad at its gust's and flutter's peak, laid over and short of the ground.
- **The sway's frequency does not follow the wind and its amplitude does**: the flutter keeps its 0.9 Hz over the square root of the part's length, and the lean and the flutter scale together, by the load, so the sway about the mean lean grows with it (Jackson et al. 2021 found the motion's spectral slope constant from medium to high winds: no damping or amplification appears in a storm).
- **A step of the live mean is followed, not jumped** (`renderer::FloraWindLag`, held by the GPU scene): engine-view's `;` and `'` step the mean by a Beaufort force in one frame, and the trees take that mean through a critically damped second-order response at 0.3 Hz, a fundamental sway's order (the engine's choice; the rate is continuous, there is no overshoot, and it is stepped exactly, so it does not depend on how the frames cut the seconds). The scene's turbulence and the forced gust, smooth already, pass as they are. Two seconds after a step the lean has gone 90 % of the way.
- **The bounds follow the wind** (W154's second leg): a swaying instance's record is padded for a rung of a ladder of loads, main's padding at the lowest, and the sway's load is held at the rung's, so every vertex stays inside its padded spheres whatever the wind; the rung climbs at once as the wind's ceiling passes it and comes down a rung each three seconds it stays under the rung below, and a step rewrites the swaying records a budget a frame ([what a storm costs](renderer.md#what-a-storm-costs) has the rule, its cost and its cases). **A calm session pays for no storm**: at calm and on a mean day every record is main's. The still rule of [a swaying mesh's form by ring](renderer.md#a-swaying-meshs-form-by-ring) measures its reach at its own wind by `flora_bounds_padding`, the storm's law's bound.

What a viewer reads as a storm and the engine does not draw: **leaves turned to their pale side** (a leaf card's back is lit as its front; it needs a second albedo for the underside, a material's row), **leaves and twigs torn off**, and **failure** (a stem snapped or a root plate lifted near 42 m/s). The crown drawn downwind and the thrash of its parts are the law above. **A far ring's still forms lean in a storm** (W154's second leg): whether a ring's form of a swaying mesh stands still is still decided at load from its reach at `renderer.forms.still_wind` (by default the session's mean day), and nothing of a storm reached such a form; now a still form's record is sheared about its foot by its mesh's mean lean times the load past the rule's wind, so a stand leans downwind as the wind rises, by about 0.02 of its height a unit of load for a broadleaf or a conifer and 0.05 for a palm (a 20 m oak's crown 1.4 m downwind at a gale, 3 m at force 12), and stands exactly as main drew it at the rule's wind and under. Its sway about the lean is not drawn, and **the far forest's merged tiles past the outer ring still stand**: the forest edge the first leg saw stand across a lake at a gale was those, 2.7 km out. [The far forest leans](renderer.md#the-far-forest-leans) says what the eye resolves there and what is left.
### Motion under water

Roadmap W182 (2026-12-16; the sources and the numbers are [plants under water](../experiments/plants-under-water.md)). **Off by default** (`renderer.flora.water`): off, the host is asked nothing and every pose is the bytes it was. On, **a tree whose foot stands in water** has every part whose rest axis runs under the surface there bent by the water as a dry part is by the wind. Each swaying instance's foot is put to the host's water question **once, when the tree is placed** (`FrameFlora::water`; engine-view answers from its water query: wet or dry, the level, the depth, a channel's solved flow), and the answer is kept: nothing it says moves until the water has a live state, so a steady frame asks nothing, and a streamed tile's trees are asked as they land. A tree that leaves takes its answer with it: the last tree moves into its place in the list with its own answer (`flora_remove_instance`), so a tile that leaves and one that lands in the same tick never trade answers. engine-view's report counts it (`flora.water`: the trees, the wet, those under a drawn train, the questions). **engine-host does not answer yet**: its `render.*` sessions name no water question, so with the tunable on they draw every tree dry where engine-view draws them wet.

- **The load is the water's dynamic pressure**: a water speed's strength over the compliance table's mean day is U / 0.173 m/s (5 m/s times the square root of air's density over water's), past 1 by the species' streamlining law, held at the frame's padding load, and capped short of turning past the flow (`flora_bend_cap`). A 0.5 m/s stream bends a submerged twig as a gale does a crown.
- **A part is wet by the moment of its wet stretch**: s1² − s0² of its length's fractions under the surface. Its turn is the water's times that share plus the wind's times the rest, so a part crossing the surface is continuous in the level and a dry part is the wind's to the bit.
- **The waves are the ones drawn beside the tree**: where it stands in a body whose shore train the GPU scene draws (an open body's swell, the sky's, or a wind's peak wave), the GPU scene keeps that train's field from the load (`FloraDrawnTrain`, 16 bytes a texel of the body's depth map, kept only when the tunable is on at the load) and reads it at the tree's foot: the height there, shoaled by linear theory and **broken at 0.78 of the depth** (McCowan's index, the one the water's own train breaks by), the way the train travels there (the arrival's gradient) and its **phase from the arrival field the crests stand by**, so a branch swings with the crest beside it. The near-bed orbital velocity under it is linear wave theory's over the depth (`flora_wave_orbit`, which holds any wave at the breaking height); a part short against the water's excursion follows the velocity, one long against it the displacement, and the wave's share of its angle is held to atan(excursion / length) (Luhar & Nepf 2016).
- **The angle goes as the flow across a part**: zero along its axis, rising smoothly as the flow swings across it, so a current with a wave across it never snaps a part between bent and straight.

What it does not do yet: the field kind's blades in water (the wetland's sedges and reeds); a tree on a bank whose limbs hang over the water from a dry foot (only the foot is asked); a swell set during a session (the hand swell, a sky's track) or any other water that moves, which waits for the water's live state; engine-host's answer; buoyancy; a submerged canopy's own waving; the water's demand on the padding ladder. The page has each. `content/test-scenes/willow-shallows` is the scene whose trees stand in water.

## The branching species

After the palm, two species a forest is made of (roadmap G61): `engine.flora.Broadleaf`, a
deciduous tree, and `engine.flora.Conifer`, a pine or spruce, each a struct of the flora schema
with its ranges (`broadleaf_in_range`, `conifer_in_range` refuse a field out of range by name), a
solver file of its own (`src/broadleaf.cpp`, `src/conifer.cpp`, over the shared shapes in
`src/kit.h`) and the same `.flora.json` dispatch: the file's `species` — `"broadleaf"` or
`"conifer"` — picks the member the solver reads. Both make two primitives, **bark** (closed tubes,
one-sided, cones on) and **leaves** (two-sided card sprays, cones off), and the motion contract.

**Why self-similar branching and not space colonisation.** Space colonisation grows a tree towards
attraction points, which makes beautiful crowns, but its branch count is whatever the simulation
ends with: the triangle count is known only after growing, a budget can only be met by growing again
or pruning afterwards, and a pruned branch moves every motion id after it. Seeded recursive
branching knows its whole structure from the parameters — the named orders' counts and, for the
broadleaf and the ancient tree, the [allometric recursion](#allometry)'s sizes and ratios — so the
solver counts the triangles of a plan *before* it builds, exactly as the palm does, walks the same
kind of ladder, and never drops a part. (Self-organising growth is roadmap G74, proposed; what it
would add and cost is in [tree allometry](../experiments/tree-allometry.md#g74-what-self-organising-growth-would-add).) It is also the cheaper thing to keep deterministic: a fixed
number of draws per shoot from a stream per order, where colonisation's nearest-point searches
order their work by floating-point distances.

**The structure is grown once, at a fixed resolution, whatever the budget.** Every shoot's axis is
grown at 16 rows (the trunk at 32), its children placed along that axis, and a mesh is the axis
resampled at the plan's rows: so a lower budget changes how finely a shoot is drawn, never where it
is, and the motion parts' pivots, directions and lengths are the same bits on every rung (the test
holds them).

**The shapes** (`kit.h`). A shoot's axis grows from its bud along a direction that **turns towards
the light** (`upturn`, a share of 40° over its length, negative for a weeping habit) — a rotation
about the axis the two directions span, slowing as it aligns, so it never overshoots — and
**wanders** by up to `wander_deg` a step; its frame is parallel-transported, so a tube never
twists. A **tube** is a tapered closed cylinder along it, capped by a cone, open at the base inside
its parent, its UVs in metres (round the circumference and along the axis) so a tiled bark set lies
on it unstretched. A **spray** is leaves or needle bundles on a twig: the twig's centre line split
into equal steps, two cards on each step (one either side, `leaf_angle_deg` towards the tip, lifted
15° out of the spray's level plane), consecutive cards sharing their centre-line vertices — so a
spray is **one connected surface** the LOD builder collapses along the twig (the palm's lesson) —
and every card's UV the **full card** (card *i* spans *u* in [*i*, *i* + 1], one side *v* in [0, 1]
and the other [0, −1]), so a one-leaf image sampled with repeat lies on every card whole.

### Allometry

**A bigger tree is more tree, not a scaled-up one** (roadmap G73, 2026-10-20; the sources, the
constants and the measurements are [tree allometry](../experiments/tree-allometry.md)). The
broadleaf's and the ancient tree's crowns (and the shrub's and, since G81, the [birch's](#the-birch)) are one recursion (`kit.h`, "the allometric crown") from
the shoots of their named orders — the broadleaf's limbs, the ancient tree's
limbs past their runs and its trunk's top — down to a **terminal twig of the species' own size**,
and the leaves on it are **one leaf a card, at the species' size**, on a 3 m tree and a 150 m one.
Until G73 the ancient tree was the broadleaf scaled up, six fixed orders ending in 5 m twigs of
1.4 m cards, which the owner's first walk under it read as giant leaves.

| Rule | Species constant, or what scales | Where it comes from |
|---|---|---|
| A node's children share its cross-section: R^Δ = Σ r^Δ, the leader `leader_share` of it and the laterals the rest equally | `area_exponent` Δ (2; measured trees 1.8–2.3) and `leader_share`, the species'; the radii scale | the pipe model, da Vinci's rule (Shinozaki 1964, Eloy 2011) |
| A shoot of the recursion bears `branching_ratio` − 1 laterals along its distal part and a leader at its tip; the named roots bear `branches` laterals | `branching_ratio` (4) the species' | Horton–Strahler's bifurcation ratio, 3 to 5 |
| A child is `length_ratio` of its parent's length; a root's laterals `branch_length` of its length | `length_ratio` (0.63) the species' | WBE's n^(−1/3) |
| A shoot whose thinnest child would be thinner than `twig_radius_m` is a **terminal twig**, `twig_length_m` long | the twig's radius and length are the species', never the tree's | Corner's rules; WBE's invariant terminal unit |
| So the twigs number about (R / r_twig)^Δ and the orders about 1 + log_Rb of that | both scale with size: the oak's 3,384 twigs over 8 orders, the ancient tree's 214,834 over 12 (its wide crown before the habits, G79) | follows |
| The card count is `leaf_area_index` × the crown's footprint ÷ one card's area (`leaf_width` × `leaf_length_m`²), spread over the twigs as evenly as integers go, each at most `leaves` a side — and, on a spray, at most what the twig's length holds at the leaf's spacing | LAI and the leaf the species'; the tip-hull footprint scales (with a `4 * leaf_length²` allocation floor for first sapling leaves) | the leaf area index (Asner et al. 2003) |
| Where a spray's twigs cannot hold that count at the leaf's spacing, a terminal twig's spare pipes — (r / r_twig)^Δ less the one it is — leave it as **leafy twigs** of the species' radius and length, as many as the deficit needs, never more than the pipes allow | nothing new: the twig, the leaf and Δ are the species'; how many grow follows from the LAI | the pipe model: a pipe serves a unit of leaf (Shinozaki 1964) |
| The broadleaf's `trunk_radius_m` of 0 is 0.35 m × (H / 12 m)^(1 / `allometry_exponent`) | the exponent the species' (2/3) | McMahon's elastic similarity, H ∝ D^(2/3) |
| The crown's radius is the limbs' reach, a share of the height for the broadleaf | scales as H ∝ D^(2/3) | crown ∝ D^0.6–0.8 |
| The lowest limbs shed, apical control weak in an old crown | `crown_base` / `limb_low_m` and `leader_share`, the recipe's | Hallé, Oldeman and Tomlinson 1978; deriving them from age is G74 |

These are the initial growth allocations. G129 reconciles broadleaf/birch wood afterward:
outgoing area is removed as each branch emerges, with a five-percent authored radius taper
per axis. Mature stems redistribute unused leader support to the existing scaffolds; terminal
class bounds include that maximum gain, without adding growth orders or changing bud counts.
The trunk retains a small residual shoot and continues through its upper scaffold(s). The
continuation grows its turn before its lateral shoots, and the meshed overlap shares its actual
cross-section. Branch bases start buried and sweep outward; existing ring intervals sample
their junctions. Motion pivots and weights follow the swept path's arc length.
The [branch-taper grounding](../experiments/tree-branch-taper.md) separates these approximations
from the measurements and records dependent deadwood/litter changes.

**A card is always a whole leaf** (G129 follow-up, 2026-11-07). A spray lays its cards
`card_step` = leaf width ÷ sin(`leaf_angle_deg`) apart from the twig's tip back
(`crown_twig_room`: floor(length ÷ `card_step`) a side, at most `leaves`). Until this rule a twig
asked for more cards than its length held spread them over its length anyway, and every card came
out shorter than its leaf: the young trees asked for six a side on a 0.7 m twig that holds four, so
the 6 m tree realised LAI 2.85 of the 4 it asked for (3.24 before the leader fix widened its hull)
and the 4 m one 2.38. Now `crown_add_leaf_twigs` (the broadleaf's `grow`, sprays only) compares the
cards with the twigs' room and, where they do not fit, grows the deficit as leafy twigs: a terminal
twig of radius r stands for floor((r / `twig_radius_m`)^Δ) unit pipes, the recursion's terminal
criterion leaves it up to 2.07 r_twig thick on the default (four pipes), and each spare pipe can
leave it as a twig of the species' radius and length from three to nine tenths along it, on the golden
angle, folded into the part its twig rides (never a part of its own: the part list and the 400-part
cap do not move). The deficit is divided by the room of the shortest new twig and spread over the
twigs by spare pipes; the cards are then laid to a common level per twig and the rest one more on
the twigs with room (`crown_distribute_spaced`). The footprint stays the recursion's tip hull. A
crown whose twigs already hold the even distribution — the 12 m default, the 24 m and 32 m
trees measured (their twigs grow as H³ and their footprint as H²), and every simple- and
compound-leaf profile, which space their own leaves — is untouched to
the byte. On the default broadleaf at 30,000 triangles: 4 m, 96 → 196 twigs, LAI 2.38 → 3.89;
6 m, 312 → 535 twigs (the pipe rule allows 957), LAI 2.85 → 3.89 (106.2 m² of leaf where it was
78.0); 8 m, 855 → 873 twigs, LAI 3.87 → 3.90. The card counts and the triangles are the same (the
cards were always there, only shorter); the twigs' wood is not drawn on a spray's rungs, so the
new twigs cost no triangle; the trees gain an order where a leafy twig grows from the deepest
twig (the 6 m tree's 5 → 6). The [taper page](../experiments/tree-branch-taper.md#the-young-broadleafs-leaf-area-g129-follow-up-2026-11-07)
has the allocation's numbers.

**The structure never depends on the budget.** Every shoot is grown once, from a splitmix64 stream of
its own (its index in the depth-first order), so a draw added to one shoot moves no other. Shoots of
the **part class** and up (the finest radius class whose shoots, with every coarser one, number at
most 400 for the broadleaf and 2,000 for the ancient tree) are motion parts with grown axes, eight
rows at the structure's resolution; every finer shoot — the twigs among them — is **folded** into
the part it grows from: a straight segment that takes half its turn towards the light at once,
riding that part at the station where its branch left it (its vertices carry that part and that
one bend weight). A part is a tube on every rung; a folded shoot is a tube of one row on the rungs
whose `wood_class` reaches its class, and nothing on the rest; its leaves are always there. The old
fields still read: `twigs` (and the ancient tree's `sub_branches`) cap a shoot's laterals, `leaves`
caps a twig's cards a side, and `branches` is the limbs' own laterals.

#### The budget of a crown

The ladder may change a tree's detail but **never its structure**, because graphics presets pick
rungs and gameplay must not change with them (the owner, 2026-10-20): on every rung the same
shoots with the same axes, radii, parents and pivots, the same part ids, the same load-bearing
flags, the same structural table byte for byte, and the same motion parts; a rung drops tube rows
and sides, leaf cards, and the finer orders' wood folded into its part, nothing else
(`allometry_tests.cpp` holds the part list and the table identical on every rung of the default
broadleaf and ancient tree). The order, rung by rung: the finest wood first (a centimetre's shoot is
under a pixel past a few metres), then rows and cross-sections, then the finer orders' wood folded
one radius class at a time up to the part class, then the trunk's, and only where the budget
forces it **the cards merged up the hierarchy, finest first**: at merge level *m* a twig's cards
gather on its ancestor *m* orders up (never past a part) into one spray of about the twigs' cards a
side whose cards reach as far as that sub-tree does — a **branch-group card** — then those sprays'
cards halved, then the last rows. On the default ancient tree the merge starts at the ninth rung, on
any budget under about 1.15 million triangles, and a merge-1 card is 1.22 m; on the oak at the third,
under about 38,000, a 1.04 m card. A merged card drawn opaque is a parallelogram again; alpha-masked
cluster textures (R65) baked from the solver's own finest geometry (R89) are what make it read as
foliage ([tree allometry](../experiments/tree-allometry.md#what-the-aaa-pipelines-do-with-a-million-leaves)).

**What the renderer reads of a crown's leaves** (R69 stage 7; [renderer](renderer.md#stage-7-a-crowns-shade-as-a-prior),
[the grounding](../experiments/crown-shade-grounding.md)). At load the renderer gathers a tree
mesh's finest alpha-tested cards into a grid of leaf area density and keeps each cell's mean
transmitted fraction of diffuse light, Beer-Lambert through the tree's own leaves, as the prior
its indirect light is read through. It takes a card's leaf as 0.7 of its triangles (`leaf_width`
on the default broadleaf) and G = 0.5 for every species; counted that way the oak holds 0.46 m²
of leaf a cubic metre of its leafy cells, the tall spruce 1.47 and the young spruce 4.0. A
species whose `leaf_width` or leaf angles are far from those has its shade off by that much: the
solver handing over each mesh's leaf area and angle is the mend, and is not built. A crown whose
leaves are not alpha-tested (the date palm's fronds) has no prior.

### The impostor chain

**G87 (2026-10-24):** branch-group representations now contain three orthogonal masked quads
in the fitted frame, sharing one subtree element and transition. Sixteen representative subtrees
need 48 tiles (a 7 × 7 atlas at the default); when every group has a representative, it samples its
own tiles. The far tree keeps four vertical viewing directions but partitions each into four
depth slices: at most 16 planes, each baking only its slice's whole triangles. The default far
atlas is 1024 × 1024. Coverage compares each entire three-plane group, and the whole source tree
against all far slices. These replace the single-plane groups and unsliced star described in the
historical R89/R91 measurements below. They preserve volume across viewing angles without a
runtime camera-facing billboard or a new shader; high overhead views remain an approximation.

**What the far forest reads** (R111, 2026-10-31; [renderer](renderer.md#the-far-forest),
[ADR-0059](../adr/0059-the-far-forest-is-the-renderers-per-world-tile.md)). Past a streamed world's
ring the renderer merges each world tile's trees into one mesh of their **coarsest form** — the
clusters of the container's DAG whose parent error is terminal, which for a tree with this chain is
the star and nothing else (the bark's last level is the empty one at the star's error) — with the
star's material and its atlases as the container has them, found again by their built textures' keys,
so the far form adds no bake and no texture. It finds the star's four directions from the planes'
own normals and draws, past its measured error, a cross of two of them (the farthest vertex of a
dropped plane from a kept one, as the star's own error is measured here). A conifer had no chain
until G120 and the far forest took its decimated top, heavier and not a star — the needle-less far
pines the owner saw on v25 ([below](#the-conifers-chain-g120)); anything
under `renderer.far_forest.min_height_m` (4 m) is left out. Nothing here changed for it:
`k_flora_version` and the solver's bytes are as they were.

The build host now supplies encoded images through `MeshGeneratorHosts::read_image`. The CPU
bake samples actual base-colour RGB and leaf alpha, with sRGB decoding, bilinear repeat sampling,
material factors, bark UV scale and the material's alpha cutoff. Its coverage measurement uses
the same sampler. A red maple therefore stays red through the baked levels. The canonical flora
source hash additionally covers the bytes of the consumed base-colour, normal and roughness
images of both materials (the last two since G93); same-path edits invalidate the tree. The renderer's generator host and `engine-content flora` share this path. The
hash takes each image's hash from the host's `hash_image` when it has one (since W75: a load's one
identity per image, a material pack's from its index, so a cooked forest reads no base colour to key
its trees) and from the bytes otherwise — the same number either way.
**Which recipes the images key is the answer the bake asks too** (`far_bake`, flora.cpp; G321,
2026-12-22): it says, in `solve_flora`'s order, which families hand back a chain, which of those
sample images (all but the sward) and whether the recipe's resolutions ask for a level; the build
refuses levels it does not expect. A list beside the key had missed five tree profiles until G122
and, until G321, the five shrub profiles: an edit to a leaf or bark image their recipe names served
the old star from the cache (a fetched pack's image was keyed by the hashes in its `pack.json`).
`impostor_tests.cpp` walks every kind of recipe and flips a byte of each image. **What rebuilds**:
a shrub profile's container that bakes a star and whose materials name an image (a recipe's or a
pack's), once; no other key moves, nor any without images.
Direct pure calls without an image host retain solver colours and the ellipse fallback, and the
faces' geometry normals and the leaf's scalar roughness. Solver cache version **9** invalidated
the previous geometry and atlases. Normal and roughness images are baked since G93 (the bake
paragraph below).

The geometric foliage changes and explicit source-budget compromises are recorded in
[G87's audit](../experiments/tree-profile-audit.md#terminal-foliage-and-distance-follow-up).

Roadmap R89 (2026-10-21; the grounding and the switch distances are in [tree
allometry](../experiments/tree-allometry.md#what-the-aaa-pipelines-do-with-a-million-leaves)). The
budget ladder above picks **one** rung for a whole tree; the chain gives the same tree's coarser
forms to the cluster DAG as **authored levels** above its finest leaves
([geometry](geometry.md#authored-levels)), so a far tree draws them and a near one its leaves, with no
preset chosen. The broadleaf, the ancient tree, (since G81) the birch and (since G120) the conifers —
`engine.flora.Conifer` and the evergreen profiles — build it (`card_bake_px`, default 64, and
`impostor_px`, default 256; 0 turns either off); every other species is the container it was.

| Level | What it is | Its error |
|---|---|---|
| finest | the plan's leaves, decimated as before, cut where the first card level's error starts | the simplifier's |
| branch-group *k* (*k* = 1, 2, …) | **one card a sub-tree**: every spray's leaves gather on their root *k* orders up (never past a part — the ladder's merge rule), and the sub-tree becomes one two-sided masked quad in the plane its leaves lie nearest (the least-variance plane of their vertices, a fixed-sweep Jacobi in double) the size of their extent in it, riding the root's part | the farthest any leaf vertex of any sub-tree lies from its card — the parallax a card cannot show — or half a baked texel on the largest card, whichever is larger |
| the tree | a **star of planes**: four vertical through the trunk's axis 45° apart, each two-sided, each the tree's extent in it (R91 dropped the level plane R89 had at the crown's mid-height: from near that height it was edge-on, a thin dark line across the tree, and hiding it by the view's angle would make the coverage a function of the view on every path; from high above the four read as a cross, which is R90's octahedral frames' case); the bark hands over to it (its DAG's last level is an empty one at the same error) | the farthest any vertex lies from any of the four planes — about the crown's radius |

The levels stop where a step merges nothing more (every root a part) or at six. **The error formula**:
a card shows its geometry exactly from its baked view; seen at an angle θ off it, a point *δ* from the
plane is drawn *δ* sin θ from where it is, so over every view the error is *δ*max — the level's
`parallax` — and a level is chosen at *d* = *e* · `proj_scale` / threshold + *r* from its sphere's
centre (*r* the sphere the chain's transitions share). That is honest and it is large: the 12 m oak's
first card level switches in at about 580 m at 1080p and its star at about 7.8 km; the elder grove's
in [tree allometry](../experiments/tree-allometry.md#what-the-aaa-pipelines-do-with-a-million-leaves).
R91 brought them in: each card group switches on its own sub-tree's sphere, and by its coverage error under its own threshold (below), so the oak's first cards come in about 28 m from a group and the star at about 420 m.

**The bake** (`bake_level`, `src/impostor.cpp`): an orthographic view per tile from the plane's front,
rasterized on the CPU — vertices snapped to 1/256 of a texel, edge functions in 64-bit integers with
the top-left rule, 4 × 4 samples a texel, nearest-first by depth along the view — then resolved to an
RGBA8 colour (sRGB through `texture::linear_to_srgb8`, alpha the samples covered) and an RGBA8
**tangent-space normal** (the faces' normals turned to the viewer, in the tile's u, v and normal
axes). **What it shades with** (corrected 2026-10-27, G-area row G93, after the forest proof of
concept's leaf audit): `bake_chain` reads the pack's **base-colour images** of the bark and leaf
materials through the host's `read_image` (`MeshGeneratorHosts`) and `surface_sample` samples them,
bilinearly and wrapped, at each covered sample's interpolated UV: the leaf's alpha, against the
material's cutoff, cuts the leaf out exactly as the near card is cut, and the bark's image is
tiled by the pack's own UV scale; the material's base-colour factor multiplies either. Only where
a material has no image (no host reader, or no path) does the bake fall back to the factor alone,
and to the ellipse the card holds for a masked leaf.

**The rest of the pack (G93, 2026-10-28)**: the same read gives the bake each material's
**normal map** and **metallic-roughness image** (`BakeLook::*_normal_image`, `*_roughness_image`),
where the pack's set names them, and a covered sample reads them at the UV it reads the colour at,
with the same bilinear, wrapped filter. *The normal*: the face's geometry normal, turned to the
viewer, is the base the map perturbs and not a replacement for it. A triangle's tangent frame is
built the way the resolve builds the near surface's (`tangent_frame` in `material.slang`,
`triangle_frame` in `impostor.cpp`: T and B from the edges against the UV deltas, T made orthogonal
to the face normal and B to both, B keeping the UV island's handedness and `-dP/dv` since R202, so a
map's +Y is up the image, [one tangent-space convention](../experiments/tangent-space-convention.md));
the map's vector is read as the resolve reads it (x and y from the texel, z rebuilt as BC5 stores it,
x and y widened by the material's `normal_scale`, renormalized), taken into the world by that frame
and then into the card's own frame as the resolve derives it — x along the view's u, y along minus
its v (the card's v rises with the view's up, so its bitangent is -v), z its normal — so a leaf
standing at an angle to its card bends the card's texel by what the same leaf bends the near
surface. Until R202 both frames were the other way up, and the sward's ground under its cards was
baked +Y up beside cards baked +Y down. The convention (`k_baked_normal_convention`) is what is
baked, not the tree's shape, so it is folded into the container's key (`container_hash`) of every
family that bakes a normal, which is every family whose solver hands back an impostor chain: a
regeneration form, the alpine and shrub profiles, every tree species, `broadleaf`, `conifer`,
`birch`, `ancient` and the sward. The willow, the orchard, the plain shrub, the fern, the tuft, the
herb, the meadow plant, the roots and the date palm bake none and their keys do not take it
(`bakes_normals` in `flora.h` names the families from the species alone, before any solve, and
`flora: bakes_normals answers as the solver's dispatch does` solves one recipe per branch of
`solve_flora` and holds its answer to whether the solve handed back a chain), and
neither does `flora_source_hash`, the shape the deadwood and the litter key by. Outside flora the
one other bake through `bake_level` is the wetland's far cards, and `wetland::source_hash` folds
the same constant in beside `k_wetland_version`; the sward's ground bake in `engine-content`
writes to a directory it is named and is not cached. So one step of `k_baked_normal_convention`
rebuilds every cached bake, and a family's or the wetland's version covers its shape alone.
`k_flora_version` went to 14 as well, since half the families that bake key on a version of their
own. A texel's
normal is still the mean of its covered
samples' vectors, renormalized: it shortens where the samples disagree, the length is lost at the
bake, and the texture step builds the atlas's R97 variance chain from the bytes like any normal
map, which is where the lost length comes back as roughness. A triangle with degenerate UVs keeps
the face's normal, as the near surface leaves its normal alone. *The roughness*: a sample's
roughness is the image's G times the material's factor (a pack's leaf set carries factor 1), or
the scalar without an image, and a texel is the covered samples' mean. It is written as a **third
image per level**, glTF's metallic-roughness packing (R 255, G roughness, B 0), embedded beside the
colour and the normal; the level's material names it with a factor of one and a metallic of zero.
**A level whose bark and leaf have no roughness image has no third image and is the two images it
was**, with the leaf material's scalar. A texel nothing covers holds 255 in G, the roughest, so a
filter blends the least specular value into a card's edge. The bark's maps ride the star's trunk
the same way, with the pack's UV scales. What stays as it was: the colour, the alpha, the layout,
the atlas sizes and the coverage measurement (`measure_level` reads colour alone, so every level's
coverage error is the number it was). The base also stays the face's where a leaf's vertex normals
are not: the near surface shades with the interpolated vertex normal, the bake with the face's.

**The key**: the bytes change only where a set names a normal or roughness image, and so does the
source hash, which mixes in each such image's hash as it does the base colour's, so an entry built
before is not trusted; a tree of a pack with neither keeps the hash, the key and the bytes it had.
`k_flora_version` did not move (11): a bump would rebuild every species of every cache for a change
that reaches only the trees whose pack has these maps. The forest proof of concept's leaf set
(`broadleaf/leaf` in `world/v5/materials`) has a flat normal map and a constant 0.84 roughness, so
for it the change is the roughness and a normal that is flat to the byte (measured: the baked
atlas's mean normal agrees to 0.001 and its roughness is 0.84 where the scalar was the solver's);
the relief is in the tests (`impostor_tests.cpp`: a uniform tilt reaches the card's frame, in an
aligned and a turned UV layout; a flat map is the bake's old bytes; a roughness image is carried
per texel times its factor).

A branch-group level bakes **16 representative sub-trees**
(spread evenly over the groups' order) into a 4 × 4 atlas of 64-texel tiles, and every card samples
one of them by its root's hash — tens of thousands of sub-trees each baked would be hundreds of
megabytes, and a sub-tree's picture is statistically its neighbours'. The tree bakes its five planes
into a 2 × 2 atlas of 256-texel tiles (512 × 512) of the bark and the finest leaves. Each atlas pair
is embedded in the container as PNG (sections 21 and 22) and drawn by a material of its own after the
species' — white, alpha-tested at one half, two-sided, the colour as base colour and the normal as a
normal map — so the texture step builds them like any embedded image (BC7 and BC5 with mips), and
the renderer draws them with R65's masked variants and its ordinary tangent frames, with no new
shader. **Section 38** (`ClusterFileImpostor`, 48 bytes a level) records what each level is, its
material, atlas and error; `engine-content info` prints it as `impostors`.

**The plane fit is by area** (R91): each triangle counts by its area with its exact second moment, where R89 averaged the vertices — a spray's cards share their centre-line vertices, so the twig's line outweighed the leaves either side of it and a sub-tree of a few sprays could take the plane through its twigs edge-on to the leaves and bake as a sliver.

**Every card switches on its own sub-tree** (R91; [geometry](geometry.md#an-authored-hierarchy-one-sphere-a-sub-tree)). The solver records how the chain nests — every finest leaf triangle's first-level card (`TreeLevels::leaf_element`), every card's card one level up (`TreeLevel::parent_of_element`; a sub-tree's root k + 1 orders up is its k-th root's one order up, so all of a card's sprays agree), and the last level's cards in the star — and the leaves' part is built by `build_cluster_lod_hierarchy`: a group of up to a cluster's worth of cards (16 quads) switches on the sphere of exactly the sub-trees it stands for, so the far side of a crown is cards while the near side is leaves. The bark is decimated as before and hands over to the star, the one transition the parts share. With the chain, the finest leaves are alpha-tested even without a pack's image (a mask of the factor alone keeps every pixel), so the cross-fade into the first cards is a screen door on both sides.

**The coverage bake** (`measure_level`, R91). A card is judged by what it changes at the pixel, not by the parallax of a point off its plane, so each level also carries a **coverage error**: its `feature_m` — what it stands in for, the square root of an element's area: a leaf for the first branch-group level, a card of the level below for the next, the last level's card for the star — times its **difference** D, measured at build time. The bake's own fixed-point rasterizer draws each representative sub-tree's finest geometry (shaded flat, cut to the leaf where the bake cuts) and the card that stands for it (its tile of the level's atlas, masked at one half, nearest texel) from a ring of sixteen orthographic views — eight azimuths at the horizon, four 30° above and four below — at four texels to the feature (16 to 96 a side, 2 × 2 samples a texel), and pools, texel by texel, the coverage difference Σ|a − b| / Σ max(a, b) (a soft one minus the overlap) and the mean colour difference where both draw; D = 1 − (1 − coverage)(1 − colour). The star compares the whole tree with its four planes. The errors are kept rising level by level. Section 38's last two words carry the coverage error and D; section 39 carries each cluster's own and parent coverage (geometry.md, "Two errors"). Measured (`engine-content info`, 2026-10-21):

| | Oak (12 m): coverage error, D | Ancient tree (100 m): coverage error, D |
|---|---|---|
| first cards | 0.15 m, 0.90 | 0.20 m, 0.89 |
| second | 0.92 m, 0.86 | 1.01 m, 0.84 |
| third | 1.54 m, 0.83 | 1.63 m, 0.79 |
| fourth | 2.25 m, 0.77 | 2.32 m, 0.75 |
| fifth | — | 3.11 m, 0.69 |
| the star | 2.25 m (raised to the level below's), 0.28 | 3.12 m (raised), 0.45 |

A card differs from its leaves by eight or nine tenths at four texels a leaf — one plane for a three-dimensional spray, a tile shared with fifteen other sub-trees, edge-on from some of the ring — which is what the threshold is fitted against ([renderer](renderer.md#the-foliage-threshold)). The star differs least because at four texels to a top-level card its planes and the crown are both blobs.

**What it holds**: the solver's mesh is its bytes with the chain asked for (the cards are appended
after everything, their triangles kept apart); the atlases and the coverage bake are the same bytes every time and on
every toolchain (`impostor_tests.cpp` pins the 8 m oak's card and tree atlases, and since G120 an 8 m spruce's); every card names a parent and every leaf a card; the star is chosen 1 % past its switch distance and not 1 % inside it, by the geometric error alone and by the coverage error under a foliage threshold, with nothing else drawn past it; some distance draws the crown's near leaves and far cards at once; sections 38 and 39 round-trip. Drawn (`systems/renderer/tests/impostor_view_tests.cpp`), the 8 m oak's star from its +z plane's baked view shares 63% of its silhouette with the finest leaves' and is within 12.5 of 255 in colour where both draw — bounds of one half and 50 held by the test ([tree allometry](../experiments/tree-allometry.md#what-r89-built-and-where-it-switches-2026-10-21) has the costs). **Not built**: a true octahedral
atlas (the brief's 8 × 8 views blended by direction) needs coverage that depends on the view, and
R65's mask is a function of the UV alone on every path — the rasterizers, the rays and the shadow
maps — which a static star of planes satisfies and a view-chosen octahedral frame does not; and the
dithered cross-fade at a switch, which needs both levels drawn across a band (roadmap rows in
[tree allometry](../experiments/tree-allometry.md#what-the-aaa-pipelines-do-with-a-million-leaves)).

#### The conifer's chain (G120)

**Why the conifers had none** (2026-11-01, the owner's v25 flight: the far pines and spruces read
sparse and popped in at the far forest's hand-over). Not a stale build: `engine-content flora` at
83af2e3c over the proof of concept's `pine-0` recipe makes source hash 0x9598e6eef2b0d6b9 and build key
0x995d988f97abd8d0, and the POC's cache holds exactly that entry, 1,559 clusters and no section 38.
The conifer solver took no `TreeLevels` at all: `solve_tree` handed the chain to the branching
profiles only, `resolve` never copied `Tree::card_bake_px`/`impostor_px` into the `Conifer` it
builds, and `engine.flora.Conifer` had neither field — so every pine, spruce, cedar, fir, hemlock,
juniper and bare `conifer` container's coarsest form was the simplifier's top of a needle-card DAG,
which is what R111's far forest drew past the ring.

**What it builds.** The conifer grows no allometric crown, so the chain gathers on a crown of the
conifer's own shoots, built beside the needles only when the chain is asked for: the trunk and
every branch a part, every lateral a shoot riding its branch. `crown_levels` walks it by the
broadleaf's rule, never past a part, so a lateral's spray gathers on its branch, a branch's own
spray is its branch's and the leader's tuft is the trunk's: **one branch-group level, one
three-plane card group a live branch** (a whole branch with its curtains of laterals is the
sub-tree a far eye resolves: a 17 m spruce's branches are 0.3 to 3.6 m long), riding the branch's
part at 0.7, then **the star**, exactly the broadleaf's (`tree_star`, four directions of four depth
slices). A plan that folds the laterals into their branch's spray has one spray a branch, so the
step merges nothing and the star stands over the needles alone. The mesh up to the cards is the
plain solve's bytes. `engine.flora.Conifer` carries the two fields (`@version(3)`: `card_bake_px`
64, `impostor_px` 256, 0 turns either off) and the evergreen profiles take `Tree`'s. The key:
`k_conifer_chain_version` (1) is mixed into the source hash a container of every species the
conifer solver builds records, and no other's, and the bake's images key them as they key the
broadleaves (`flora_source_hash_with`), so every conifer entry rebuilds and no broadleaf's moves —
`k_flora_version` stays 11, since a bump would rebuild every tree of every cache. The version is
not in `flora_source_hash`, the tree's parameters, because the deadwood keys the tree it kills by
that and solves it without the chain: mixed there first, it rebuilt 569 dead spruces and pines of
the v25 cache for a star none of them draws ([the measurement](../experiments/conifer-far-form-2026-11-01.md)).

#### The coverage under the mask

A baked texel's alpha is the share of its 4 × 4 samples the geometry covers, and every level is
alpha-tested at one half, so a texel a third covered draws nothing and one two thirds covered
draws whole. A broadleaf's opaque leaves hardly notice; a foliated-shoot image is a quarter to a
third opaque by design ([conifer shoots](../experiments/conifer-shoots.md)), so on a conifer the
mask is a coin tossed on most of the crown. **The conifer's levels are baked with the coverage
kept** (`ImpostorSpec::coverage_dither`): a covered texel passes the mask with the probability of
its coverage times the level's `coverage_scale`, against a threshold hashed from its place in the
atlas (splitmix64, integers only), and its alpha keeps its coverage's order on its side of the
mask — the bake-time form of hashed alpha testing (Wyman and McGuire, [*Hashed Alpha
Testing*](https://research.nvidia.com/labs/rtr/publication/wyman2017hashed), I3D 2017) and of
alpha distribution (Yuksel, [*Alpha Distribution for Alpha
Testing*](https://cemyuksel.com/research/alphadistribution/), PACM CGIT, I3D 2018): the share of a
region's texels the mask keeps is a number the bake chose, and the texture step's
coverage-preserving mips keep that share at every level. Then **`bake_matched` chooses it**: the
coverage bake's own comparison (`measure_level`, now reporting `LevelMeasure` — the coverage each
side draws over the ring of sixteen views, and `kept`, the cards' over the geometry's) is solved for
kept = 1 by three steps of regula falsi on `coverage_scale` from (0, 0)–(256, kept), each trial the
same bake under another mask (the coverage reads back from the alpha), and the nearest is kept;
never above 256, so a level that draws less than its needles keeps all it has. **Why it fits down
and not up**: the star draws every needle in each of its four directions, so between its planes a
sparse crown is drawn up to four times over, and a plain star of a pine draws 1.6 times the needles'
coverage — a far pine denser than its near form, which pops the other way at the switch. Measured
over the proof of concept's recipes with its pack (`engine-content flora --materials
world/v22/materials`, msvc-debug):

| level | `pine-0` (60,000 budget): kept, D | `spruce-0` (17 m `conifer`): kept, D |
|---|---|---|
| branch cards, plain mask | 1.150, 0.644 | 1.025, 0.580 |
| branch cards, coverage kept and fitted | 0.999 (scale 215), 0.652 | 0.944 (256), 0.585 |
| star, plain mask | 1.621, 0.502 | 1.341, 0.307 |
| star, coverage kept and fitted | 1.024 (scale 110), 0.514 | 1.079 (139), 0.310 |

`impostor_tests.cpp` holds it on a test spruce with a needle image a third opaque: the plain cards
draw 0.86 and the plain star 1.23 of the needles; kept, 0.95 and 1.07 (scale 143). D hardly moves,
since its coverage term counts texels that differ and both masks are a dither at the
measurement's scale, so the switch distances stay where the plain bake put them. **What it costs**:
the bake is drawn once and measured up to four times; `pine-0`'s container went from 0.97 s to 42 s
in msvc-debug (the star's 16 tiles of 256 texels and its measures, as every broadleaf's star
costs).

**The broadleaf's levels keep it too** (G121, 2026-11-18): the broadleaf solver — `broadleaf` and
every deciduous profile, oak, maple, elm, walnut, beech, ash, basswood, black_cherry, sycamore,
aspen, alder — bakes its cards and its star with `coverage_dither` and `bake_matched` fits them,
the conifer's rule unchanged. Its leaves are opaque, so the coin it tossed was at the leaves'
edges and the crown's gaps rather than inside a shoot, but the star's four directions over-cover a
sparse crown the same way, and so do the cards: on the 8 m test oak (`impostor_tests.cpp`, "a
broadleaf's levels keep its leaves' coverage", MSVC) the plain bake drew **1.339, 1.325 and 1.356**
of the leaves' coverage (two card levels, the star) and the kept one **1.002 (scale 178), 1.003
(183) and 1.055 (144)**; D moved from 0.642, 0.645 and 0.331 to 0.669, 0.663 and 0.338, so the
switch distances hardly move. The key: `k_broadleaf_chain_version` (1) is mixed into the
container's source hash of those species where the conifers take theirs, and not into
`flora_source_hash`, so every broadleaf entry rebuilds once with the chain and no dead tree's key
(the deadwood's) moves; the birch and the ancient tree have solvers of their own and kept the plain
mask until sweep-P1 (below). **What it costs**: up to three more bakes and measures a level when the
plain bake over-covers, as the conifer's.

**So do the birch's and the ancient tree's** (sweep-P1, 2026-11-18). Measured the same way first
(`impostor_tests.cpp`, "a birch's and an ancient tree's levels keep their leaves' coverage", MSVC):
the 14 m default birch's three card levels and star drew **1.349, 1.517, 1.408 and 1.444** of its
leaves' coverage plain — its fine pendulous branchlets the sparsest crown of the trees — and the
100 m ancient tree's (at the content build's 100,000-triangle budget) **1.307, 1.225, 1.216 and
1.341**: both over-cover as the oak did, so both solvers now set `coverage_dither`. Kept and
fitted, the birch draws **0.999 (scale 185), 1.000 (160), 0.999 (184) and 1.055 (131)** and the
ancient tree **1.002 (186), 1.005 (200), 1.003 (198) and 1.101 (130)**. The ancient tree's star is
the one level the fit's three steps (`bake_matched`, `k_match_steps`) leave a thousandth past the
conifer's tenth: it keeps 0.10 of the plain bake's 0.34 over, and the case holds it to a third.
More steps would move every species' fit, and so every flora key, and is left for a row of its
own. Each solver keys its own entries: `k_birch_chain_version` and `k_ancient_chain_version` (1)
are mixed into the container hash of `birch` and of `ancient` after the broadleaf's place, not
into `flora_source_hash`, so a world recooks its birches' and ancient trees' containers once and
nothing else, the deadwood's keys included (the forest staging: 67 birch and 4 ancient of the
3,159 flora containers it names). Nothing resident changes: the atlases are the same
size, only which texels pass the mask.

#### Atlases shared by a size class

(G230, 2026-12-23.) A recipe bakes its own atlases, so a scene that shapes
every tree pays textures by the recipe. **`FloraFile::share_atlases`** (off by default;
`atlas_share.h`) draws its size class's instead. It needs a species that can be grown from a size
alone, one with a growth profile (`FloraSpeciesInfo::profile`, the species that read `tree`), and
refuses any other, and a `regeneration`: `broadleaf`, `conifer`, `birch` and `ancient` are drawn by a
parameter block of their own, so no tree of the species stands for a class.

- **The class** is three rungs measured on the solved crown: the clear stem, the leaves' height and
  twice their farthest reach. A rung is **`atlas_class_step`** times the last, the recipe's (1.587 by
  default, 1.25 to 4, anything else refused as it is read): a quantization step, and what its width
  can move in the picture is
  [worked out](../experiments/tree-allometry.md#the-size-class-of-a-crown). The edges are products of
  the step, compared and never a logarithm, so every compiler finds the same class.
- **The stand-in**, the tree baked for a class, is the species' profile asked for the middle of the
  rungs, seeded by the class, with the recipe's materials, tile sizes and triangle budget and nothing
  else of it (not its age or vitality). It depends on no other tree, so adding one cooks that one.
- **Its images** are the same bytes in every container of the class, and a texture is keyed by its
  bytes, so they are [one upload](renderer.md#one-upload-per-distinct-image). Each container keeps its
  own copy on disk. The star's planes move to the stand-in's, scaled to this tree's height and reach
  about its trunk, so the painted trunk stands on the trunk.
- **A level is shared only** where both trees lay it out alike and the shared cards draw 0.75 to 1.25
  of this tree's coverage (`k_shared_kept_tolerance`, authored); otherwise it keeps its own bake.

**Keys.** Off, the step is not read, the canonical parameters leave both fields out and no version is
mixed in: every key and byte is what it was. On, the canonical parameters name both and the
container's key takes `k_atlas_share_version` and the step, so two steps never read each other's
containers; a built texture is keyed by its bytes, which are the stand-in's. `flora_source_hash` and
the deadwood's keys do not move.

**How much is shared**, over the ten trees of `content/flora/species/` cooked with their bakes on: at
1.587, 34 of 39 levels (elm keeps three of its five, ash and beech one each); at 1.26, 29 of 39. An
18 m maple 300 years old and its unaged twin fall in one class and hold six images in common, 3.9 MB
of the older's 4.4.

**Owed**: the saving in a scene (`engine-view`'s `textures` block, one scene cooked both ways; the
command's line says `shared_atlases` a tree), a source or a look for the two numbers, and the
crown an instance would carry. `atlas_share_tests.cpp` holds the rest.

### The broadleaf

An oak by default (12 m, `content/flora/oak.flora.json`). The **trunk** leans by `lean_deg` towards
a seeded azimuth and straightens towards the vertical; its radius is `trunk_radius_m`, or the
allometric radius of the height when that is 0 (0.35 m at 12 m, the default). `limbs` **scaffold
limbs** leave the trunk between `crown_base` and nine tenths of it on the golden angle, at
`limb_angle_deg` (the upper ones a third more upright), `limb_length` of the height long (the upper
ones down to half); by the pipe rule the trunk's top keeps `leader_share` of its cross-section and
the limbs share the rest. From every limb (`branches` laterals from a quarter of the way out, each
`branch_length` of the limb) the [allometric recursion](#allometry) grows to
the 4 mm, 0.7 m twig; a leafy twig is a spray of its cards a side, `leaf_length_m` long and
`leaf_width` of that wide, at the twig's tip, its plane laid level so the cards face the sky. In the
pre-G129 default snapshot: 2,312 twigs over 7 orders, 3,073 shoots, 16,638 cards over a 120 m² footprint — a realised
LAI of 3.9 (3.67 measured over the leaves' own hull) — and **145 parts**: the trunk, the 8 limbs
and the 136 recursion shoots of the part class (3) and up. G129 gives the stem and scaffolds branch-aware taper and smooth continuation through the upper scaffold(s), with no extra recursive top crown. With its leader fix (efe7e9c5) the default is 2,925 twigs over 7 orders, 3,890 shoots, 17,092 cards over a 123 m² footprint (LAI 3.90) and **220 parts**: the trunk, the 8 limbs, the upper leader and 210 recursion shoots of the part class (2) and up. The rise from 145 is the leader fix's allocation, not a new rule: the named budget is shared by squared axis length, so the longest limb is 0.151 m at its base where every limb was 0.1035 m, and the long lower limbs carry 42 and 36 part-class shoots where each carried 17 (the upper leader carries 4); the part class is still the finest whose shoots fit the 400-part cap. What it costs ([renderer](renderer.md#streamed-trees-sway)): 75 more parts are 75 × 80 bytes of pose in each of the table's three slot regions plus a 16-byte push state, 19.2 kB per swaying instance of a loaded scene, and about 9 µs of warm CPU posing per tree per frame at the 0.115 µs a part R93 measured; a streamed tail record stays in the 256-part class it was in at 145, so the tail's room does not move (G133). The broadleaf emits no structural table.

**The budget** (default 60,000; 8,000 to 2,000,000). The pre-G129 default was 45,280 triangles at full detail
(bark 12,004: the trunk 12 sides × 38 rows, limbs 8 × 14, the recursion's parts by the plan's edge
and row steps and its shoots of class 1 and up a row each; leaves 33,276) with no rung walked. The
ladder ([above](#the-budget-of-a-crown)): class 2's wood folded; limb rows 8 and the parts' rows
halved; the cross-sections; the folded classes one by one to the part class; the trunk's rows
halved; then the merges and the halvings; then the last rows. On 40,000 it is 39,736 (merge 0); on
25,000, 12,178 (merge 1, cards to 1.04 m); on 8,000, 5,282 (merge 2, 2.2 m); everything at its most
expensive (12 limbs, 8 branches, 10 twigs, 40 leaves) holds 8,000.

### The conifer

A spruce by default (16 m; `spruce-tall.flora.json` is 22 m, `spruce-young.flora.json` 4 m). The
**trunk** is straight (no wander, a lean taken back towards the vertical), tapering from
`trunk_radius_m` to a centimetre at the leader's tip (or 30% of the basal radius for a thin sapling). `whorls` **whorls** stand from `crown_base` to
the top, each of `branches_per_whorl` branches spaced evenly round the trunk from a seeded turn —
fewer up the crown by `thinning`, so the top tiers are sparse — at an angle from vertical running
from `bottom_angle_deg` at the lowest (past 90°: hanging below level) to `top_angle_deg` at the
top, `crown_radius_m` long at the bottom shrinking to a tenth at the top (as (1 − *t*)^0.9 of the
crown's height, a cone with full shoulders), each tip turning back up towards the light by
`upturn`. Between two whorls stand `interwhorl` shorter branches (0.45 ± 0.15 of the whorl length
there, a seeded azimuth each). The model is a Norway spruce's shoots (G80; the sources and the
numbers are [conifer shoots](../experiments/conifer-shoots.md)):

- **A branch is thin and needled on its outer years.** Its base radius is Colin and Houllier's
  largest whorl branch (second-hand, not opened: 15.9 mm + 0.978 mm per cm of breast-height diameter,
  halved) times its length over the crown's reach to the 0.8: 3.2 cm at the default's crown foot. Needles
  are on its outer `needle_years` × `shoot_growth_m` (6 years of 0.2 m: 1.2 m), so a long one's
  base is bare wood, as a spruce's is.
- **Second-order laterals**, `laterals_per_m` a metre (10) alternating sides along the branch's outer
  two needled reaches, each as long as its age allows (`lateral_length_m`, 0.7 m, a needled reach in
  from the tip; 0.3 of it at the tip; never past 0.4 of the branch), leave at 55° in the branch's
  level plane and **hang by `pendulous`**: dipped by 0.35 × `pendulous` and turned towards the ground
  by 3 × `pendulous` radians over their length. Their spray's plane holds the branch's direction, so
  a hanging lateral is a curtain (a comb spruce, 1) and a level one a plate (a plate spruce, 0); the
  default 0.7 is between brush and comb.
- **Cards stand for foliated shoots**, not needle bundles: a spray on the branch's own needled part
  (`needle_cards` a side on the longest, every other shoot at the same spacing, `needle_length_m`
  0.45 m long, splayed 55° forward) and one on every lateral (cards 0.8 as long, 50°, drooping with
  the habit). A real branch carries 20–40 laterals a metre three or four fronds deep; the solver
  builds 10 and makes each lateral's cards wide enough to reach over the next one's, which is the
  budget's trade. Every card lifts out of its spray's plane by 10° at the crown's foot and 35° at its
  top — flat shade shoots, bushy sun shoots — so no crown is all edge-on to an eye at its height. The
  leader carries a tuft.
- **A spray is folded, and its normals lean to the crown's outside** (G203's third leg,
  2026-11-15; `build_bough`, conifer.cpp; the grounding and the pictures are
  [conifer crown coverage](../experiments/conifer-crown-coverage.md#structure-not-mass-the-third-leg)).
  A spray is `build_spray`'s strip (the same stations, vertices and triangles: **the fold costs no
  triangle**, and every budget figure on this page stands), with four differences. *Folded*: every
  tip stands above or below the spray's plane, alternately, by 0.19 to 0.35 of the cards' spacing
  (a hash of the spray and the station), so two neighbouring cards meet at a ridge or a valley
  and each is a facet rolled about 20 to 35 degrees about its own length; filled with an image
  of a branchlet, a flat strip reads as a plate. *One branchlet a spacing*: u runs in the
  full-detail spacing, so a card a budget rung made twice as wide carries two branchlets side by
  side and not one stretched, and a merged card as long as a lateral carries a branchlet after a
  branchlet along it. *The image's base at the shoot on both sides*: v is 0 on the shoot and
  positive at both tips (`build_spray` gives one side −1, which a repeating sampler reads tip
  first; a filled fan did not show it, a branchlet pointing at its own branch does).
  *Normals*: a card stands for a volume of needles that stand all round their twigs, and such a
  bough takes the sun by where it is on the crown, not by which way one plane through it faces;
  with the cards' own normals every card seen face on with the sun to its side is unlit. So each
  needle vertex's normal is its card's plus the crown's outward direction there (0.8 out from the
  trunk, 0.6 up, unit) on whichever side of the card faces out: 45 degrees where the two are
  square. The blend is chosen, not published (SpeedTree's leaf normals are the same idea with a
  slider). The card's own normal has to stay in it, because the resolve turns a two-sided card's
  normal to the eye's side of its plane: a normal in the plane would be turned by the sign of
  noise. *Not done, and what the budget would pay*: a card bent along its length (a second row of
  vertices: twice the needle triangles, 16,700 more on the default), two crossed cards a shoot
  (the same), and a card's far side taking the sun through its gaps, which is the renderer's.
  Every other species' sprays are `build_spray`'s as they were.
- **The seed leaves branches out**, on streams of their own: `missing_branches` (0.05) of the branch
  slots are empty, half of those leaving a broken stub a twelfth of the branch long;
  `sparse_whorls` (0.08) of the whorls lose each branch with even odds; and the lowest `dead_share`
  (0.12) of the crown's whorls are **dead** — bare wood four fifths as thick, broken at 35–90 % of
  their length, no needles (a spruce keeps its dead branches; a closed stand's recipe raises it).
  The fates are one draw a whorl and four a slot, whatever they decide, and a slot's laterals have a
  stream of their own, so a missing branch moves nothing else: the whorls draw exactly what they drew
  before G80.

Parts: the trunk (which owns the tuft) and every branch, dead or alive, the branch's tube and all
its sprays one part, a lateral's vertices weighted by their arc from the branch's base — 179 on the
default.

**What a pack's needle image should be**: one branchlet per image, its base at the middle of
the top row and its axis along *v*, **drawn for the card it lies on and with structure, not
mass**. The card is a parallelogram: as wide as the cards stand apart along their branch (0.2 m
on the default), `needle_length_m` long (0.45 m), leaning 55 degrees forward from the branch, so
the image is squeezed across by more than two and sheared; draw the branchlet as it should stand
on the tree and map it. On it: brushes several needles thick (a spruce twig with its needles is
three to four centimetres across; a pine's tuft seven to ten), the needles inside a brush
touching, **open card a brush wide between the brushes**, a ragged outline, every needle four
texels or more, irregular. The opaque share follows from that and is about a quarter (spruce) to
a third (pine). This page asked for 25 to 35 % until G203 and for 45 to 60 % after its first
leg, which measured how much of its hull a crown covers by the image's share
([conifer crown coverage](../experiments/conifer-crown-coverage.md) has the table, and
`engine-content texture --alpha-cutoff`, which prints an image's coverage); a card filled to
half measured dense and read as a flat dark plate, and the 75 % of a crown's hull it aimed at
was the wrong forester's measure (the same page, "Which measure a hull is"). The forest's images
were about the right share and the wrong structure: threads three texels wide. A periodic image
defeats the build's coverage-preserving mips, which is half of why the first forest's spruces
read as bare branches. **The engine has such images of its own**: `engine-content matgen`
builds `spruce/needles`, `pine/needles` and `conifer/needles` ([matgen](matgen.md#spray-sets)),
read behind a fetched pack's roles; a recipe that names a `materials.leaf` image keeps its own.

**The budget** (default 40,000; 8,000 to 2,000,000). The default is 23,742 triangles at full detail
— bark 7,058, needles 16,684 — where before G80 it was 12,882 (5,510 and 7,372); the forest's three
recipes are 26,000 to 29,200 on their 40,000 ([the table](../experiments/conifer-shoots.md#the-budget)).
The ladder: branch rows 3, then 2; trunk sides 8; branch sides 3; the trunk's rows halved; the cards
halved repeatedly, on every spray; then the laterals **folded into their branch's own spray**, its
cards as long as the longest lateral (the merge the allometric crowns make, a detail rung, not a
structural one: no part moves); branch rows 1; trunk sides 6; and last the live branches' woody
tubes, their sprays then reaching to the trunk. A dead branch keeps a tube on every rung (one row of
three sides at the last), since nothing else stands for it. On 20,000 the default is 19,874 after
four rungs; on 8,000 it is 3,514 (laterals folded); everything at its most expensive (60 whorls of
10, six interwhorl branches, 20 laterals a metre of 2.5 m, 60 cards, 60 m) holds 8,000 with 4,066.

### The birch

G87 adds a full-detail path with visible terminal wood and independent, alternate 5 cm leaf
blades, each sampling the full leaf image. It first attempts the complete foliage and wood within
the requested source budget. If they do not fit, it retains the established aggregate-card ladder
below: a low-budget source mesh must not become bare just because physical leaves cost more.
Close inspection should use a source budget large enough for the full path; distance reduction
then uses the baked hierarchy. Aggregate cards are an explicit source approximation, not larger
botanical leaves. `card_length`, triangle counts and realised area expose the chosen tradeoff.

`engine.flora.Birch` (`src/birch.cpp`; version 2 since G81, 2026-10-22, grounded in
[the birch](../experiments/birch.md); recipes `birch.flora.json`, 14 m and two stems,
`birch-single.flora.json`, 18 m and one, and `birch-clump.flora.json`, a seeded clump). A silver
birch (Betula pendula): white stems, a narrow ovoid crown, and from its limbs the
[allometric recursion](#allometry) down to **slender pendulous branchlets** carrying small leaves
by the leaf area index. Version 1 was three named orders — 312 twigs of 9 cm cards on the default,
a realised LAI well under 1 — which the owner's forest read as a few limbs and strings of leaves.

**The stems.** `stems` names 1 to 5, or **0 lets the seed choose** (the default): from a splitmix64
stream of its own, a clump with `clump_chance` (0.3) and then one more stem at even odds at each
count up to `max_stems` (5) — half the clumps two stems, a quarter three. Because the count has its
own stream, **a seeded birch of n stems is byte for byte the birch with `stems = n`**, and
`birch_stems` says which a seed gives. A single stem stands at the origin, nearly upright. A
clump's stems are sprouts from one stump's root collar: their feet on a ring nine tenths of the
stoutest stem's radius out at the ground, each leaning outwards by about `stem_spread_deg` (the
stoutest half that) and straightening towards the light, the stoutest the tallest, the others 0.6
to 0.95 of its radius and shorter by elastic similarity (H ∝ D^(2/3)). Every stem is a
**load-bearing** part when its radius meets `load_bearing_min_radius_m`: the stoutest part 0, the others hanging from it at their feet.

**The crown.** `limbs` scaffold limbs on the stoutest stem (a clump's others in proportion to
their radius) leave it between `crown_base` and nine tenths of its height on the golden angle,
`limb_angle_deg` from the stem (the upper ones a half more upright), their lengths `limb_length` of
the stem's height along an ellipse widest two fifths of the way up the crown — the ovoid — their
ends arching down by a quarter of the droop. By the pipe rule the stem's top keeps `leader_share`
(0.35: the leader runs to the top) and the limbs share the rest. From every limb (`branches`
laterals) the recursion grows to the 1.5 mm, 0.6 m branchlet, and **the
branchlets hang**: a shoot of radius class `droop_class` or finer leaves its parent turned towards
the ground by `droop` × 80° (its parents' class half that, never past straight down; `CrownSpec`'s
the shared `droop` rule) — the default's terminal
twigs point 40° below level on average, and above level with no droop. The leaves are cards of the
species' own leaf (5 cm, `leaf_width` 0.7), as many as `leaf_area_index` (4.5) over the crown's
footprint asks, end to end along each side of a branchlet from its tip, lifted 30° out of the
spray's plane so a hanging branchlet's cards are not edge-on from half the azimuths. The default
reaches 4.3 m from its foot at 14 m. The bark is white (`bark`, cones on), its tubes' UVs in metres.
Parts: every stem and limb and the recursion's shoots of the part class and up (at most 160 recursive parts) — 156
on the default since the G129 leader fix (161 before); the birch emits the structural table (stems load-bearing, the rest not) and builds
the [impostor chain](#the-impostor-chain) like the broadleaf (`card_bake_px`, `impostor_px`).

**The budget** (default 50,000; 8,000 to 2,000,000). At unrestricted physical leaf detail the
single-stem default has 2,347 branchlets, 73,444 cards of 5 cm and 178,698 triangles (31,810 wood)
since the G129 leader fix (2,340, 73,210 and 178,240 before it).
Its realised LAI is 2.79 over a 41.66 m² allocation footprint (2.964 over 39.03 m² before: the
continuing leader widened the hull, and the leaf area stayed 116 m²): the finite branchlets and
physical leaf spacing bound coverage. The test holds it above 2.5, the low edge of silver birch
stands' measured 2.5–4.4 ([birch](../experiments/birch.md)), and not at the solver's own number (G133). At the normal forest budget the existing aggregate-card mode
represents more leaves with each card: 49,995 triangles, 19,654 cards of 11.67 cm, LAI 4.229
(50,000, 19,620 of 11.31 cm and 4.227 before the G129 leader fix).
Wood gives way before the cards grow beyond the configured aggregate range; only then does the
ladder merge into branch-group cards, halve cards and reduce the last rows. No rung moves a
shoot or drops a part. The default on 36,000/20,000/12,000/8,000 produces
36,000/20,000/11,998/7,998 triangles. These are the default-seed solver fixtures; the seed-17
visual review has a different footprint. The removed extra stem-tip crown does not reduce the
physical leaf size or spacing to recover its redundant leaf area; see
[G88's matched review](../experiments/tree-maturity.md#trunk-tip-density).
The `birch` and `birch-single` rows of the harness table below are version 1's historical results.

### The willow

`engine.flora.Willow` (`src/willow.cpp`; `willow.flora.json`, 11 m). A **short thick trunk** —
`trunk_height` of the tree, keeping three quarters of its girth to where it divides, load-bearing —
and `limbs` limbs from its top quarter, `limb_angle_deg` from vertical, **arching out and up** (a
turn towards the light), no longer than reaches the crown's top. `branches` branches along every
limb's outer half, out at 45°, straight for their first third and then **arching over** towards
the ground. From every branch hang `curtains` **curtains**: each leaves its branch out and 30° down
and then hangs — its axis turns towards the ground at 1.4 radians a metre times the sine between
it and plumb, so it turns fastest across the fall and slows as it hangs, the catenary-like droop of
a long thin twig — `curtain_length_m` long (±30%), **cut where it would reach the ground** (15 cm
above it, the axis truncated at its last row above; its steps stay even). A curtain is a spray of
`leaves` narrow cards a side, close along the twig (`leaf_angle_deg`, 22°), its plane facing out.
**Every curtain is its own part**, hanging from its branch, so a wind stage swings each on its own;
its structural row has no wood (radii zero). Parts: the trunk, the limbs, the branches, the
curtains — 253 on the default (210 curtains).

**The budget** (default 60,000; 12,000 to 2,000,000). The default is 28,441 at full detail (bark
4,921, leaves 23,520: 210 curtains of 28 cards a side) and the ladder walks the limbs' and branches'
rows, the cross-sections, the trunk's rows, then the cards — **the segment count of a curtain is
the ladder's**: a curtain of half the cards keeps its length, its cards twice as far apart — and the
last rows. On 12,000 the default is 7,530 (7 cards a side). The floor is 12,000 because a curtain
is never dropped: everything at its most expensive (12 limbs of 10 branches of 16 curtains, 1,920
of them) holds 12,000 with 9,954.

### The orchard tree

`engine.flora.Orchard` (`src/orchard.cpp`; `orchard-pruned.flora.json`, 4.5 m, and
`orchard-apple.flora.json`, 5.5 m, free, with fruit). An apple-like tree: a **short trunk**
(`trunk_height` of the tree), `limbs` **scaffold limbs** from its top evenly round it at
`limb_angle_deg` from vertical — an open vase — `branches` branches on each from three tenths of
the way out at 40°, and `twigs` short leafy spurs on each, every spur a spray of `leaves` cards a
side. **Pruned** (`pruned`, the default), the limbs run straight and stop under the crown's top and
every branch turns level, out from the trunk, so the crown is a **flat-topped vase** — the default is
8.4 m across and 4.2 m tall; **free**, the limbs and branches turn towards the light into a rounder,
taller crown (7.4 m across, 4.8 m tall from the same seed). `fruit` fruits on every spur (0 to 6) at
even stations along it, each an octahedron of `fruit_radius_m` hanging 2 cm under the spur, in a
**third primitive**, `fruit` (one-sided, cones on, the colour `fruit_red`/`fruit_green`/
`fruit_blue`), in its spur's part with its station's weight.

**The budget** (default 40,000; 8,000 to 2,000,000) and the broadleaf's ladder. The default is
11,954 at full detail (bark 2,954, leaves 9,000: 225 spurs of 10 cards a side); on 8,000, 5,686 (5
cards). **The fruit is never coarsened**, 8 triangles a fruit on every rung: two a spur add 3,600 to
the default, and a tree whose fruit a budget cannot hold is refused with the count (everything at
its most expensive with 6 fruits a spur needs 40,714); without fruit, everything at its most
expensive (8 limbs of 8 branches of 12 spurs, 30 cards) holds 8,000 with 5,536.

### What the harness said

**The `oak`, `ancient`, `ancient-rising` and `ancient-1m` rows below are the trees from before the
allometric crown (G73, 2026-10-20)**: their recipes now make different meshes (the oak 50,340
triangles at merge 0, the two elders 1,419,335 and 1,050,182, `ancient-1m` 454,886 on its first
merged rung), whose numbers are in [tree allometry](../experiments/tree-allometry.md), and since the
habits (G79, 2026-10-22) different again (the elders 606,450 and 386,241, `ancient-1m` 435,153 with
no rung walked; [megaflora habits](../experiments/megaflora-habits.md#what-the-recipes-come-to));
the rows are kept as what those trees measured. **The two spruce rows are from before the conifer's
shoots (G80, 2026-10-22)**: `spruce-tall` is now 23,450 triangles and `spruce-young` 4,062
([conifer shoots](../experiments/conifer-shoots.md#the-budget)); the harness has not been run on them
since.

The same measurements as the palms' (below), over the three recipes, 2026-10-18:

| Tree | Triangles | Clusters / levels | Islands | Seam vertices | Smallest island (texels) | Collapse share | FLIP | PSNR / SSIM |
|---|---|---|---|---|---|---|---|---|
| `oak` | 27,356 | 848 / 11 | 498 | 5.1% | 5,475,665 | 0.567 (204 of 360) | **0.0065** | 36.6 / 0.993 |
| `spruce-tall` | 13,058 | 410 / 9 | 272 | 14.5% | 295,087 | 0.465 (79 of 170) | **0.0039** | 38.2 / 0.994 |
| `spruce-young` | 3,442 | 112 / 8 | 72 | 14.0% | 69,530 | 0.739 (34 of 46) | **0.0009** | 46.0 / 0.999 |

All three pass every threshold, the young spruce's collapse narrowly: at the harness's framing a
4 m tree of 3,442 triangles is a few dozen clusters, and a card spray's coarsest level is a strip
of a few triangles it keeps. The picture error is a third of the palms' and less, because a card is
a surface with area to lose gradually where a leaflet is a sliver a pixel wide. Islands: one a
spray and one a tube, which is the layout rule again.

**What they look like** (`content/test-scenes/grove/`, offscreen captures, not committed): trees,
at once — limbs and twigs with leaves on them, whorled spruces with drooping lower tiers — and
stylized, because a card is an opaque parallelogram until alpha-tested cards (R65) give it a leaf's
outline: the spruce's sprays read as flat green strips close up, the oak's leaves as tiles. The
shapes are right for the cards an image will be cut into.

**The second batch** (2026-10-19), the same measurements by the same procedure — `engine-content
flora`, `engine-content stats`, the coarse (1 px) and finest (0.05 px) cuts through engine-host at
640 x 640 from the fit orbit, FLIP from `engine-image compare`; a scratch script outside the
repository, msvc-debug, RTX 5090, captures under the GPU lock, none of it a timing. The thresholds
as above; the collapse is judged where the finest cut has at least 3 pairs per 1,000 object pixels,
which every row here has (4.2 to 142):

| Tree | Triangles | Clusters / levels | Islands | Seam vertices | Smallest island (texels) | Collapse share | FLIP | PSNR / SSIM |
|---|---|---|---|---|---|---|---|---|
| `birch` | 18,796 | 575 / 10 | 338 | 4.6% | 2,323,280 | 0.532 (132 of 248) | **0.0056** | 36.5 / 0.993 |
| `birch-single` | 10,760 | 331 / 9 | 195 | 4.5% | 5,490,459 | 0.424 (61 of 144) | **0.0047** | 35.1 / 0.992 |
| `willow` | 28,441 | 806 / 10 | 253 | 4.1% | 7,255,769 | 0.561 (207 of 369) | **0.0125** | 31.1 / 0.983 |
| `orchard-pruned` | 11,954 | 385 / 10 | 256 | 5.9% | 1,857,452 | 0.597 (95 of 159) | **0.0044** | 37.5 / 0.995 |
| `orchard-apple` | 15,554 | 521 / 10 | 481 | 4.6% | 2,255,718 | 0.653 (147 of 225) | **0.0026** | 39.9 / 0.998 |
| `ancient` (300,000) | 196,301 | 5,631 / 13 | 2,179 | 4.3% | 36,909,816 | 0.313 (689 of 2,199) | **0.0100** | 33.9 / 0.987 |
| `ancient-rising` (300,000) | 176,912 | 5,081 / 13 | 1,961 | 4.3% | 24,434,176 | 0.296 (590 of 1,995) | **0.0074** | 35.2 / 0.991 |
| `ancient-1m` (1,000,000) | 945,961 | 26,081 / 16 | 5,379 | 1.2% | 27,234,368 | 0.160 (1,892 of 11,859) | **0.0063** | 38.5 / 0.993 |

Every recipe passes every threshold at its default budget. **What failed on the way**: the first
`orchard-apple` (two fruits a spur, 8 cards) drew 0.771 of its finest cut's pairs coarse — over the
0.75 — because a fruit is a closed octahedron of its own, a component the simplifier cannot
collapse into anything, so its clusters are on every level, as the palm's collar boots are; the
recipe now has one fruit a spur and 12 cards and draws 0.653. The willow's FLIP is the batch's
highest because its curtains are long thin strips seen edge-on from the orbit, the palms' lesson
again (a strip's coarse level moves its edge by a pixel, and a pixel is the strip).

**The megaflora's rungs** — the default ancient tree's parameters on smaller budgets:

| Budget | Triangles | Rungs walked | Clusters / levels | Collapse share | FLIP | PSNR / SSIM |
|---|---|---|---|---|---|---|
| 300,000 | 196,301 | 0 | 5,631 / 13 | 0.313 | **0.0100** | 33.9 / 0.987 |
| 100,000 | 76,703 | 9 (8 cards) | 2,541 / 12 | 0.482 | **0.0095** | 33.7 / 0.988 |
| 30,000 | 26,303 | 12 (1 card) | 974 / 10 | 0.830 (fails) | **0.0018** | 42.2 / 0.998 |
| 12,000 | 11,448 | 14, the bottom | 592 / 9 | 1.000 (fails) | **0.0000** | identical |

The two coarsest rungs fail the collapse and pass the picture, and the reason is that they *are*
the far form already: a twig of one card a side is four triangles whose every collapse moves a
0.9–1.4 m card by more than this framing's pixel (a 100 m tree in 640 pixels is 0.2 m a pixel), so
at 1 px the DAG's coarse cut is its finest. The DAG still coarsens them at a distance, where its
error is under the threshold; the harness's question — does a dense mesh collapse at this framing
— is not one a mesh at its ladder's floor can answer yes to. Use the rungs for a forest's far trees
and the default or `ancient-1m` for the trees the camera walks under.

## Megaflora

`Ancient` version 5 adds `primary_length_scale` and `secondary_length_scale` (0.5–3, default 1).
They scale the first curved scaffold after a run and its first fork daughters independently.
The straight platform run, later fork lengths, renewal shoots, fine lateral lengths and leaf
dimensions do not inherit these multipliers. The enlarged wood and its relocated crown loads
enter the existing strength calculation; if overloaded, its common length cap still shortens the
whole limb system, including finer branches. `AncientLimb::asked_m` includes the expansion.
The village comparison uses 2 and 1.5, authored fantasy proportions rather than botanical
constants. Defaults preserve existing natural-tree proportions.

`engine.flora.Ancient` (`src/ancient.cpp`; `ancient-emergent.flora.json`, `ancient-spreading.flora.json`
and `ancient-mixed.flora.json`, one of each habit; `ancient.flora.json` and `ancient-rising.flora.json`,
the elder grove's two; `ancient-1m.flora.json`, 110 m on a million triangles): a tree large enough to
build a village in — the fantasy RPG's elven
villages span trees, with platforms, bridges, ramps and huts in and between them (roadmap G63) —
so its trunk is 4 to 25 m across, it stands 40 to 150 m, and its major limbs are 1 to 5 m thick.

**Why a species and not a scale regime on the broadleaf.** A `scale` field on `Broadleaf` would
have had to leave every byte of the oak where it is — the broadleaf's pin — while changing what its
trunk is (buttressed, hollowed, straight), what its limbs are (a straight run and then a crown limb),
and how many orders of branching it has (five, not three). Every one of those is a branch in the
broadleaf's code paths that the oak would then pass through, so the oak's bytes would rest on
every such branch being taken the old way at scale 1. A species of its own shares the kit (`kit.h`:
the axis, the tube, the spray, and the helpers added for this batch) and nothing else, so the oak
cannot move, and its ranges are its own. What it no longer has of its own is a twig and a leaf of
the tree's size: since G73 its twig is 0.8 m and 6 mm in radius and its leaf 0.3 m, the species'
on a 40 m tree and a 150 m one, and its size shows as more orders and more twigs
([allometry](#allometry)); until then a 100 m tree's twig was 5 m and its card 1.4 m.

**The trunk** is straight — a lean of up to 8° and no wander — so the structural rule holds for it
exactly; its foot is sunk a metre (`k_sink_m`) so the flare meets uneven ground. Its **core** tapers
linearly from `trunk_radius_m` to `taper` of it at the trunk's top (0.8 of the height, or 8% of it
above the highest limb, at most 0.9; a decurrent habit's trunk ends lower, below). **Buttresses**: `buttresses` fins evenly round the foot from a
seeded turn, each nudged by up to a quarter of the gap, each its own reach (`buttress_reach` of the
core ± 25%) and height (`buttress_height_m` ± 30%); the surface's radius is the core's times
(1 + Σ reach × (1 − h/height)² × (1 − x²)³), *x* the angle from the fin's ridge over its half-width
(0.12 of the gap), so a fin is a plate thickest at its ridge, sweeping in to the core by its height
— the default foot reaches 11 m from the axis on a 5 m core, and 1.4 buttress heights up the bark is
the core to a micrometre. **Hollows**: `hollows` doorway-sized cavities (`hollow_width_m` ×
`hollow_height_m`, `hollow_depth` of the core deep), the first with its floor at `hollow_sill_m`
and each next `hollow_spacing_m` above, each in the middle of a gap between two buttresses (every
other gap from a seeded one). The trunk is a grid of rows and columns at the plan's even steps
**with the doorways' sills, lintels and jambs and the fins' ridges and flanks pinned into it**, so a
doorway is the size asked on every rung of the ladder and a fin keeps its ridge however few columns
the trunk has; the seam sits in the widest stretch of circle between the doorways. A hollow is the
window's own vertices moved `depth` in along the doorway's axis — the back wall, following the
trunk's curve — and the rim duplicated (its own normals) with walls from the rim to the back: a
flat floor at the sill, a flat lintel, jambs parallel to the axis. `flora::ancient_hollows`
(`structure.h`) gives each one's sill, inward and up directions and size from the parameters alone,
which is what a hut placed in one reads; the test fires a segment through the doorway (open), on
into the back wall (closed) and down from inside onto the floor.

**The habit** (`habit`, G79; [megaflora habits](../experiments/megaflora-habits.md) has the
sources): the crown's architecture, and every limb field left at 0 is its.

| | `emergent` (the default) | `spreading` | `mixed` |
|---|---|---|---|
| Real form | the giant sequoia, an old Douglas-fir | the open-grown oak, the monkeypod | the two together; the tropical emergents come closest — the rarer, fantastical choice |
| Limbs (`limbs`) | 7 | 6 | 8 |
| The limb band (`limb_low_m`, `limb_high_m`) | 0.5 to 0.75 of the height | 0.2 to 0.3 | 0.55 to 0.7 |
| The trunk | excurrent: through to 0.8–0.9 of the height, a crown on its top | decurrent: ends 2% of the height above its highest limb, where it dissolves into them | decurrent |
| Crown width over height (`crown_spread`) | 0.6 | 1.5 | 0.9 |
| The lowest limb's radius (`limb_radius_m`) | 0.42 of the core there | 0.45 | 0.42 |
| The highest run's rise above the lowest's | 25° | 45° | 35° |
| Forks past the run (`forks`) | 2 | 4 | 4 |
| The limb past its run turns up by | 50° (× (0.6 + 0.4 `upturn`)) | 15° | 15° |
| Dead stubs on the clear bole | 4 | none | 3 |

A decurrent trunk tapers only as far as an excurrent one of the tree's height would have where it
stops — `taper` is then the core's share at the tree's top — so the limbs take the section it
still has. **A stated field keeps working**: an old recipe's `limb_low_m`, `limb_run_m` or
`limb_reach_m` is the band, the run or the length asked, and the habit fills in what it does not
say (`Ancient` version 4 made the six limb fields' defaults 0 and added `habit`, `crown_spread`,
`forks`, `wood_rupture_mpa` and `wood_density`; a version-3 file reads as it did, its unstated
limb fields the default habit's).

**The major limbs**: `limbs` of them through the band on the golden angle, each round the trunk by
up to 0.45 rad more from the seed, each its own vigour (±15% of its length), thickness (±10%) and
rise (±3°); the upper ones thinner by the habit's share. **The run** is straight — `limb_rise_deg`
above level for the lowest (default 4°) and the habit's rise more for the highest — from inside the
trunk (half the core radius out from its axis), tapering to 0.85 of its base: **that is where
platforms go**, straight, and load-bearing at 0.25 m and more. Asked, a run is `limb_run_m` (the
highest 0.65 of it); unasked it is the habit's share of the limb (0.25 to 0.3) and at least 4 m past
the bark, so every habit's lowest limb has one. **Past the run** the limb is a chain of named
segments: the first, then a fork into two daughters (at the first fork one time in five three) at
the end of every segment for `forks` levels, each daughter 0.8 (emergent) or 0.85 of its parent's
length. The daughters share their parent's section by the pipe rule (`area_exponent`), the greater
0.5 to 0.74 of it, and **the greater one deviates the less**: the two directions weighted by their
sections sum to the parent's (Murray 1927), the fork's whole angle 50° to 65° in a plane the habit
tilts from level (a spreading tree's daughters splay sideways, an emergent's one up and one out).
Every segment swings from side to side on a seeded wave by up to the habit's 14° to 35°, wanders by
half `wander_deg` a step, droops under its load over its first half and turns up over its second
([below](#limbs-a-wood-could-carry)); an inner segment tapers to 0.92 of its base, a last one to the
recursion's leader. One time in five to ten the last fork's lesser daughter is **a broken stub** —
three tenths of its length, blunt and bare — and an emergent's or a mixed tree's clear bole carries
the habit's few **dead stubs** of shed limbs, short and drooping, never in a hollow. From the last
segments the [allometric recursion](#allometry) grows (`branches` laterals from 0.15 of the way out,
each 2.5 × `branch_length` of the segment's own length, then self-similar orders by the pipe rule
down to the species' twig, 6 mm in radius and 0.8 m long, whose cards are leaves 0.3 m long); an
inner segment now carries four laterals from a crown rooted at 0.55 of its radius, with 1.2 times
the terminal crown's lateral length, and the runs carry renewed uprights (G85). The trunk's top carries a crown (an excurrent
trunk's) or a few shoots between its limbs (a decurrent one's).

**G79 measurements, before G85's renewal:** on the default 100 m tree, 7 limbs from 50 to 75 m up, 58 named segments past their runs (3 broken),
4 stubs, and **496 parts** — the trunk, the runs, the segments, the stubs and the recursion's shoots
of the part class and up; a crown 55 m across and 93 m tall. The spreading recipe
(`ancient-spreading.flora.json`, 50 m) is 70 m across and 39 m tall on six limbs, 231 segments; the
mixed (`ancient-mixed.flora.json`, 80 m) 67 by 81 m on eight, 308; `ancient-emergent.flora.json` is
a 100 m emergent of another seed. **The old straight-limbed tree is gone**: `ancient.flora.json`
(elder A) retains nine limbs from 30 to 62 m, a requested 24 m run and 36 m past it. G85 increases
its authored limb radius from 1.6 to 1.8 m to carry the denser crown while retaining an 8 m clear
walking span; its renewal stays at the trunk-side crotch. The mechanical cap still sizes every run.

### Limbs a wood could carry

**A limb is never longer than its wood could carry** ([megaflora
habits](../experiments/megaflora-habits.md#limbs-a-wood-could-carry) has the model's sources and the
numbers it comes to). By the pipe model a limb system carries about its base's section of wood out to
its tips, so the bending moment at the base of each of its parts — the run and every segment — is the
green wood's weight (`wood_density`, 1,000 kg/m³) times the sections times their horizontal lever
arms, summed as vectors over everything the part carries, with the crown the recursion grows past
each last segment counted as its section over 2.5 of its laterals' length a third of that on. The
stress at the part's base, 4M / (π r³), is held under the allowable: the green wood's modulus of
rupture (`wood_rupture_mpa`, 50 MPa, green white oak) times 0.6 for a decade's sustained load over a
static factor of safety of 2 — 15 MPa. **A limb asked for more is shortened, run and all, by one
factor**: lengths scale and sections stay, so moments scale by its square, and k = √(1 / peak) puts
the worst part on the limit. The limb is grown at its asked length, sized, and grown again at its
size (the draws were all made first, so a shortened limb is the same limb, shorter); the run never
falls below 2 m past the bark. Level and loaded, a segment **droops** — a turn down over its first
half of up to 14° at its wood's limit, in proportion to its load and to how level it is, and the turn
back up and beyond over its second: the elbow of an oak's long low limb, which is a limb's base angle
falling as it grew heavier and its tip recurving by reaction wood, not the elastic sag (centimetres
on a limb metres thick). `flora::ancient_limbs` (`structure.h`) gives each limb's height and base
radius, the length asked, the share the wood kept, its reach seen from above, its peak stress against
the allowable, and its segments and broken stubs, from the parameters alone; the test holds every
limb under its allowable stress. On the default tree no limb is shortened (the worst at 14.2 of 15
MPa); on the spreading recipe five of six are, to 0.64 to 0.86 of what they were asked; on the forest
village's anchor recipes (20 m runs and 28 m past them near level) every limb but one, the lowest to
0.81.

**The budget** (default 1,500,000; 20,000 to 4,000,000). The default 100 m tree is 321,954 triangles
at full detail — bark 160,046 (the trunk 96 columns plus the pinned ones by a row a 0.6 m, the runs 32 ×
12, every segment one row a 1.5 m and one side per 0.2 m of circumference up to 20 rows and 24 sides,
the stubs, the recursion's parts and its shoots of class 2 and up), leaves 161,908 — with no rung
walked; it was 1,419,335 until the habits, its wide crown's footprint carrying four times the leaves
(the leaf count is the leaf area index over the footprint). The ladder ([above](#the-budget-of-a-crown)):
the parts', the runs' and the segments' rows; the recursion's cross-sections; the trunk's columns and
the runs' and segments' sides; the folded wood class by class to the part class; the trunk's rows
halved; every order's sides again; the trunk to 40 columns and its rows halved again; then the
merges and the halvings; and last two rungs of everything's rows and sides (the fins' flank pins go,
their ridges stay). On 100,000 it is 50,882 after 10 rungs, and its floor, **20,000**, holds 18,114
after 12; everything at its most limbs and laterals holds it too (14,357 after 27 rungs, 746 parts):
the part cap is what bounds it. `ancient-1m` (110 m on a million triangles) is 435,153 with no rung
walked. **What it costs** (msvc-release, a shared machine, so upper bounds): `engine-content flora`
builds elder A's container in 4.2 s (22,800 clusters, 13 levels), the emergent recipe's in 2.7 s.

### The structural table

What a structure solver — platforms, bridges, ramps and huts in and between trees — needs beyond
the motion contract's pivot, direction, length and parent is **how thick each part is** and
**which parts may carry a structure** (`include/domain/flora/structure.h`). Every species of the
second batch emits it beside the motion contract, `Motion::structure`: one
`geometry::ClusterFileStructuralPart` (16 bytes) **per part, in id order** — the part's id, its
`base_radius` and `tip_radius` in metres, and `flags`:

| Flag | Meaning |
|---|---|
| `k_structural_load_bearing` (1) | a trunk, a stem, a major limb: a structure may hang from it; its base radius is at least the species' `load_bearing_min_radius` |
| `k_structural_straight` (2) | its axis is the segment from `pivot` along `direction` for `length`, to the millimetre |
| `k_structural_collider` (4) | it stops a walker though nothing hangs from it: a shrub's stout stem ("The shrub") |
| `k_structural_foliage` (8) | leaves or needles ride it: the walker's push reaches it as far as they stand out (an eighth of its length) when that is more than its wood's radius (A45; the broadleaf and the conifer set it, `mark_foliage`) |
| `k_structural_full_sway` (16) | a load-bearing part that keeps its class's full compliance in the wind: it carries load (it collides, a structure may rest on it) without being held nearly still at `k_flora_load_bearing` (A45's third leg; the broadleaf's and the conifer's trunks, nothing else) |

**The rule a structure solver may rely on.** Records come parent-first (their order is the parts'),
so one pass meets every parent before its children. A part's axis is the segment from its pivot
along its direction for its length (`structural_point`), and its radius at arc *s* is linear from
`base_radius` at the pivot to `tip_radius` at the far end (`structural_radius`). That holds
**exactly for a part flagged straight** — the megaflora's trunk and every run; the test measures
every vertex of every straight tube at its structural radius from the segment to 2 mm — and a part
without the flag curves (it turns towards the light, wanders or hangs), its segment being its rest
tangent's, so **a structure anchors to straight load-bearing parts**. A radius never grows along a
part, nor from a parent into its child where the child leaves it. A part with no wood (a spray of
leaf cards, a willow's curtain) records radii of zero. The megaflora's trunk records its **core**:
its buttresses stand outside the core radius in the bottom `buttress_height_m` (up to 1.3 of it),
and its hollows cut into it where `ancient_hollows` says. The minimum radii a load-bearing part
reaches inside each species' ranges: birch 0.018 m (the thinnest clump stem of the thinnest birch,
0.03 m × 0.6), willow 0.08 m, orchard 0.04 m, ancient 0.25 m (since G79 a threshold: a run or a limb segment is load-bearing when
it is at least that at its base, so a limb's segments carry the flag as far out as they are that
thick); the default ancient tree's load-bearing parts are its 5 m core, its seven runs 1.2 m at the
lowest limb to 0.69 m at the highest (2.4 m to 1.4 m thick), every limb's first segment past its run
and its later segments down to 0.25 m — 56 parts.

**In the container** the table is **section 37**, `structural_parts`, resident, appended after the
motion contract and **written only when a species emits it**: the palm emits none (its fronds are
leaf parts and its trunk the only wood) and an imported mesh's container never has it. **The
broadleaf and the conifer emit it since A45** (2026-11-15): until then they opened their parts with
the helper that knows no radius (`Emitter::begin_part`), so an oak, a beech, an ash, a maple, a
walnut, a spruce, a pine or a fir — most of the proof of concept's forest — offered a game module's
`supports_near` no limb at all (its need 95), while the birch and the willow beside them did. The rule
is now the one every tree solver follows: **every part has its row, the trunk load-bearing** (as the
willow's and the orchard's trunk and the birch's stems are), every named limb, recursion shoot,
conifer branch (live or dead) and compound leaf's rachis its radii and no flag. What it costs: 16
bytes a part, resident with the mesh, not per instance — the default broadleaf's 220 rows are 3,520
bytes, a default oak's 80 are 1,280, the determinism test's 10 m pine's 105 are 1,680 — and section 15's
identity takes `k_flora_structure_version`, so those species' containers rebuild (and nothing else of
them moves: the determinism test's broadleaf and pine differ from their containers before A45 in
sections 15 and 37 alone). **What the table does not change: the sway and the collision.** "Load-bearing"
had meant both "it carries load" and "it is held nearly still"; the two solvers' trunks are the first
and not the second, so they are flagged `k_structural_full_sway` as well (`k_flora_structure_version`
3) and keep their class's compliance. Measured by the renderer's `flora_motion_tests.cpp` ("a
broadleaf's and a conifer's trunk sway as with no table") over twelve seconds of a mean wind (strength
1; 2 doubles every figure), the trunk's top and an outer limb's tip move **exactly as with no table**,
to the bit, and every part's compliance is the same: the default broadleaf's (10.7 m) top 6.2 cm on
average and 11.3 at most, its 5.8 m limb's tip 18.4 and 30.2; a default oak's (10.2 m) 5.8 and 10.8,
its 7.6 m limb 23.7 and 40.6; a default spruce's (20 m) 14.7 and 28.8, its 3.4 m bough 11.9 and 21.0.
(A45's first two legs had the trunk at the quarter: the tops moved 1.5, 1.5 and 3.7 cm.) Neither
main's figures nor the quarter are grounded — the stiffness table above is chosen by eye, the quarter
for the ancient's village-carrying limbs — and the birch, willow, orchard, ancient, shrubs and
understory keep the quarter (the same file's birch case); grounding trunk sway in measurements is a
row of its own. The collision is the same parts as with no table: with none, part 0 alone collides
(`flora_part_collides`), and with the table the load-bearing parts, which for these two solvers are
the trunk alone — **no limb collided before the table, and none does now** (one part of 220, 80 and
179 in the default broadleaf, oak and spruce, the same test). What still differs from no table:

| Behaviour | With no table (before A45) | With the table |
|---|---|---|
| sway (trunk, limbs, every part's compliance) | by class | the same, to the bit |
| collision | part 0 | part 0 (the trunk, load-bearing), the same parts |
| a leafy or needled part's push reach | `k_flora_leaf_reach` × length | the same (`k_structural_foliage`): 176 of 219 pushable parts of the default broadleaf, 69 of 79 of an oak, 144 of 178 of a spruce |
| a bare wooden part's push reach (a dead branch, a bare limb) | `k_flora_leaf_reach` × length: mean 0.31 m (broadleaf, 43 parts), 0.73 m (oak, 10), 0.18 m (spruce, 34) | its wood's radius: 0.06, 0.14 and 0.02 m |
| supports a module's `supports_near` finds | the top alone | every part with a radius (limbs, branches), and the top |
| a climber's holds (`assets::host_mesh_of`) | part 0 | the load-bearing parts: part 0 |

A reader refuses a record naming a part the motion table
does not have, or out of order. The default ancient tree's table is 496 rows (7,936 bytes); the
first 15 are what a village plan reads: the trunk (5.0 → 2.0 m), and seven runs, each followed by
the first segment of its limb past it (part 1 + 2i is limb i's run, the order `ancient_limbs`
reports them in); the limbs' later segments, the bole's stubs and the recursion come after.

### Walking a limb

A flora mesh is a static body of the scene's collision like any other mesh ([scene
collision](scene_collision.md), "What gets no body": a tree is not in that list), its proxy the
coarsest cut of its DAG within 5 cm, so a limb is walkable if a walker can get onto it.
`apps/engine_view/tests/walk_limb_view_tests.cpp` puts one there: on the committed
[`elder-grove`](../../content/test-scenes/elder-grove/README.md) (copied with its recipes into the
test's scratch directory), it solves each ancient tree's recipe, takes the lowest run from the
structural table, and starts a walker standing on it 2.5 m out from the bark, facing along it, W
held, replayed **offscreen** (msvc-debug, RTX 5090, 2026-10-22; the walker's defaults: capsule 1.8 m
by 0.3 m, 1.5 m/s, 40° slope limit, 0.35 m step). **The case holds the first 15 m, or as much of the
run as its wood left past the start less a metre** (since G79 a run is no longer than its wood could
carry, and elder A's asked 24 m keeps 15.0):

> **The numbers below are G79's (2026-10-22).** G85 (fa343854, 2026-10-23) raised elder A's limb
> radius from 1.6 to 1.8 m for the fuller crown and halved the automatic runs' share, so the wood now
> keeps a 13.64 m level run and the walk's figures moved; fa343854's measurement is in
> [tree growth rules](../experiments/tree-growth-rules.md) (the walk: 8.73 m moved at six seconds).
> This paragraph is kept as the G79 record until the case is re-measured and rewritten.

- **The near-level run** (elder A, 30.0 m up, 3.6° above level, 15.0 m kept of the 24 asked, 2.9 m
  thick tapering to 2.48): the walker walks the 10.5 m of it past its start at 1.5 m/s, **its feet
  within 1.3 mm of the bark** and 0.06 mm aside at its end — the case holds those 9.5 m to 15 cm.
  **At the run's end** it walks on, onto the limb's first segment past it, which meanders and turns
  up: its feet 0.2 m over the run's line 16 m out, it walks **off the side** at 17.5 m and falls
  32 m to the ground, then walks on across the grove until something stops it.
- **The 20° run** (elder B, 30.0 m up, 19.1° above level, 24 m long — its wood keeps all of it,
  a rising limb's lever being short — 2.7 m thick): it climbs at 1.34 m/s along the slope, but
  **drifts sideways off the crest** — 0.42 m aside after 13 m, 0.83 m after 17.6 m, its feet
  sinking 0.25 m below the crest line as it moves onto the limb's flank — and walks off its side at
  1.0 m aside and falls 39 m.

**What the walker lacks for ramps and platforms.** It has a 40° slope limit and a 0.35 m step and
**nothing else**: it does not refuse a ledge, so it walks off the end or the side of any limb or
platform at walking speed, and a structure that must keep it on needs a rail or a lip it cannot
step (over 0.35 m); a slope under the limit holds a walker standing still but not one walking
across a curved surface — on a round limb sloped at 20° it slides off the crest by about 5 cm a
metre, so **a ramp should be a flat-topped deck on the limb, not the bare limb**; a slope over 40°
(the limb past its run as it turns up) is one it slides back down; and it has no notion of a
platform moving or a limb swaying (every body is static, [scene collision](scene_collision.md),
"Nothing moves" — wind on the trees, S66, will need the collision to follow the deform or the
structures to be anchored to parts that do not sway). A near-level run is a floor as it stands: a
walker stays on its crest the length of it.

## The understory

### Alpine mats, rosettes and dwarf scrub (G125)

Three named profiles use `engine.flora.Alpine`: `silene_acaulis` (a domed cushion of
narrow, opposite leaves), `saxifraga_paniculata` (basal, cupped rosettes) and
`salix_herbacea` (low leafy shoots connected by prostrate woody axes). Their botanical
dimensions, source ranges and deliberate sampling approximations are recorded in
[alpine growth forms](../experiments/alpine-growth-forms.md). They share the flora mesh
registry, material bake, distance cuts and authored/scatter placement; no scene generator
or per-frame/GPU record is added. See the [specimen scene](../../content/test-scenes/alpine/README.md).

An isolated rock-pocket rosette, for example:

```json
{"species":"saxifraga_paniculata","alpine":{"seed":17,"shoots":1,
 "pockets":[{"x":0,"z":0,"y":0.015,"radius_m":0.02}]}}
```

`radius_m` is a root-distribution radius, default zero selects the profile (0.08, 0.065,
0.16 m respectively); an override is 0.04–0.2 m. It never scales a leaf. `shoots` is
zero for the profile (1536, 7, 96) or 1–2048; `occupancy` is 0.05–1, default 1. Each
shoot owns a random stream, so thinning preserves retained roots and organ sizes.
Up to 16 `pockets` override that single disc with authored discs: `x`, `z`, `y` in
[-8,8] m and `radius_m` in [0.005,0.2] m. At least one shoot is required per pocket;
the centred shoot always survives thinning. All roots lie on
`y = pocket.y + slope_x*x + slope_z*z`; slopes are [-1,1], default zero. Leaves may
overhang their rooting discs. Authors supply soil-filled, sheltered locations: this
does not infer shelter, conform to a rock mesh, or simulate alpine ecology.

Source budgets are 32,000 / 4,000 / 8,000 triangles. `triangle_budget=0` selects that
profile, otherwise 64–200,000. A full blade has four intervals, the coarse rung two;
woody tubes drop from five to three sides. Rungs keep every sampled shoot, leaf and
attachment. A budget below the coarsest complete form fails before emitting geometry.
The cap reserves six triangles for the optional far form, including in mesh-only solves.
`impostor_px` is 0 (disabled), 64, 128 (default) or 256. Its three baked orthogonal
planes include a top view for low mats; the whole-patch eight-pixel coverage floor
keeps separated pocket plants geometric at walking distance. The existing selection
accepts a transition when either its geometric or its coverage error fits; the
coverage floor delays this very low form beyond the individual leaf's scale.
An authored leaf hierarchy preserves the entire patch until that transition:
ordinary decimation erased most of its small independent blades at 5 m. Disabling
impostors also disables this hierarchy and returns to generic geometric LOD.

The standard `bark` and `leaf` roles accept the existing material/image overrides;
consumed basecolor, normal and roughness image bytes participate in the cache key.
`k_alpine_version=2` independently versions these cooks without moving existing flora
pins; version 2 invalidates development cooks made before the coverage correction.
`engine-content flora` reports this version for alpine recipes. `detail_tier` defaults
to rich and accepts essential/standard/rich. These low
forms are rigid, noncolliding and cast into the nearest shadow cascade only (no
traced shadow participation). Flowering, lime pores/serrations, seasonal state and
wind deformation are not modeled. The public entry points are in
`include/domain/flora/alpine.h`; `tests/alpine_tests.cpp` checks source geometry,
budgets, pocket support, schema validation, containers, cuts and deterministic hashes.

### Existing understory forms

**The shrub, herb and ground layers under the canopy** (roadmap G75, 2026-10-21; the research, the
constants and the measurements are [the understory](../experiments/understory.md)): four species a
forest's floor is made of, `engine.flora.Shrub`, `Fern`, `Tuft` and `Herb`, each a struct of the
flora schema with its ranges (`shrub_in_range`, `fern_in_range`, `tuft_in_range`, `herb_in_range`
refuse a field out of range by name), a solver file of its own (`src/shrub.cpp`, `fern.cpp`,
`tuft.cpp`, `herb.cpp`, over the kit) and the same `.flora.json` dispatch (`include/domain/flora/understory.h`).
Saplings are not a species: use the age controls in [Species maturity](#species-maturity) for young architecture. Size-only recipes still use the allometric
crown (`oak-sapling.flora.json`, a 3 m broadleaf). Leaf litter is the ground's material, and moss,
lichen and fungi are roadmap G78's, grown over a host rather than standing on the ground.

**What every one of them shares.** **Part 0 is the root** — the stool, the rhizome's crown, the
tuft's base, the herb's root — a pivot at the ground with **no geometry**, which every other part
hangs from: so nothing of a fern, a tuft or a herb is the trunk the collision keeps, and the stem, the
fronds and the blades are all parts a walker's push bends. Each emits the motion contract and the
structural table (one row a part; the root's radius the stool's or the crown's, a frond's, a
blade's, a leaf's and a flower's zero, no part load-bearing). Its structure is grown once, at a fixed
resolution, and its ladder changes only detail — never a stem, a frond, a blade, a leaf or a flower
— so the parts and the table are the same bytes on every rung.

| Species | Default | Parts | Default triangles | Budget | Primitives |
|---|---|---|---|---|---|
| `shrub` | a 4 m hazel, 16 stems | the root, 16 stems, 17 recursion parts | 23,028 | 4,000–400,000, default 30,000 | bark (one-sided), leaves |
| `fern` | a 0.9 m male fern, 14 fronds | the root, a frond each | 1,736 | 500–100,000, default 4,000 | fronds |
| `tuft` | a 0.45 m hair-grass tussock, 120 blades | the root, a blade each | 1,080 | 1,500–50,000, default 4,000 | blades |
| `herb` | a 0.6 m daisy, 8 leaves, one head | the root, the stem, a leaf each, a flower each | 190 | 1,000–50,000, default 2,500 | leaf (the stem and leaves), flower |

### The shrub

**Named shrub growth profiles (G107).** `beaked_hazel`, `bearberry`, `blackberry`,
`red_osier_dogwood` and `big_sagebrush` use `shrub_growth`, leaving the legacy `shrub`
block and its output unchanged. [Research, constants and limits](../experiments/shrub-growth-forms.md)
separate published dimensions from authored scaffold samples. A minimal recipe is
`{"species":"blackberry","shrub_growth":{"seed":17,"dead_fraction":0.25}}`.
The five forms are ascending stools, prostrate spreading stems, arching canes, multiple
overlapping rooted colonies, and sparse dry-site wood. Dogwood scaffolds and leaves are paired;
blackberry has palmate fans of three/five leaflets. Leaf cards keep species dimensions.
Dead basal stems and all descendants have no leaves and have blunt tips, sharing the bark material.

`ShrubGrowth` fields: `height_m` 0 for profile or its documented botanical envelope;
`spread` .5–2; `stems` 0 for profile or 1–40 per colony; `colonies` 0 for profile or 1–16;
`colony_radius_m` 0 for .75 profile reach or .05–8 m; `dead_fraction` -1 for profile or 0–1;
`foliage` 0–1 node occupancy; `slope_x`/`slope_z` local dy/dx and dy/dz in -1–1;
`triangle_budget` 0 for profile or 4,000–400,000; `impostor_px` 0/128/256/512/1024,
default 256; `detail_tier` essential by default. Basal feet lie on the local planting plane;
branches are prevented from crossing below it. The caller must fit that plane to the actual site.
Height is the main-axis reference, not an exact bound on the finished canopy: lateral and
seasonal shoots and the species-sized blades can extend beyond it, especially at small overrides.
These parameters and materials enter canonical identity; `k_shrub_growth_version` independently
invalidates new shrub assets, preserving legacy flora keys.

The default source caps are 30k, 12k, 30k, 90k and 16k triangles in the species order above.
They count every emitted source triangle plus a 32-triangle far-form reservation. Four rungs
reduce tube rows and sides; no rung drops a shoot, changes a motion/structural row, enlarges a
blade or redistributes leaves. An insufficient budget is refused with its required count.
The near mesh uses ordinary cluster LOD, with one baked sliced whole-shrub form above it.
The existing coverage/geometric error and fade select that form, not a fixed distance.
Bare shrubs (`foliage=0` or all dead) keep geometric LOD alone. The vertical sliced form is an
approximation from overhead, especially for low bearberry; this must be assessed in captures.

**The far form waits for the stems (G123, 2026-11-03;
[the measurement](../experiments/shrub-far-form-2026-11-03.md)).** The owner saw a red-osier
dogwood (the forest proof of concept's `understory-v22-dogwood-2`, seed 220164, standard detail)
dense and doubled from 10–12.5 m, gone when the fine geometry was forced. The star is the
broadleaf's (four vertical directions 45° apart, four depth slices each), and each direction carries
the whole thicket, so between two of them every stem is drawn once a direction, up to the star's
parallax apart (the dogwood's is 0.48 m). Two things let it in that near. *The selection*: a star
with no branch-group level beneath it takes a leaf as the feature its coverage error scales
(`TreeLevel::feature_m`, "The coverage bake"), so the dogwood's coverage error was 4.3 cm × D 0.32 =
1.4 cm, which projects to the 5 px foliage threshold 2.9 m outside its 2.9 m sphere at 1080p — the
near mesh drew only inside about 6 m (9 m at 2160 rows). *The coverage*: baked with the plain mask,
the star drew 1.35 (dogwood), 1.72 (hazel), 1.90 (bearberry), 2.04 (blackberry) and 2.06
(sagebrush) times the geometry's silhouette over the coverage bake's ring. **The rule now**: the
shrub's finishing step gives its star a **coverage floor** (`ImpostorSpec::coverage_floor_m`, carried
by `TreeLevel::coverage_floor_m`; the container build takes the larger of it and the measured
`feature_m × D`) of the basal stems' mean diameter times `geometry::k_default_foliage_px` — the
coverage error that reaches the foliage threshold exactly where a mean basal stem projects to one
pixel (`k_stem_px`, 1) — and bakes the star with the coverage kept (`coverage_dither`, G120), which
`bake_matched` fits to 0.998–1.074 of the silhouette (scales 105 to 137 of 256). A doubled stem is
then sub-pixel when the star comes in, and the floor moves with `--foliage-lod` as every foliage
switch does (at 10 px a stem is 2 px at the switch). The dogwood's star now switches in at 24 m from
its centre at 1080p and 46 m at 2160 rows; the five species' mean basal stems are 5.1 mm
(bearberry), 10 mm (blackberry), 21 mm (dogwood), 30 mm (sagebrush) and 36 mm (hazel), so their
stars come in where those are a pixel (5, 11, 21, 31 and 37 m from the sphere's edge at 1080p).
Nothing in the growth solver moved: the near mesh, the motion rows and the source budgets are the
bytes they were; `k_shrub_growth_version` 2 rebuilds every shrub-growth container (only those).
**What it costs** (the v27 scene along R115's walk, twice each way): nothing measurable at
3840×2160; about 2 ms of 44 at 11520×2160, all in the trace pass, where the surround view's sides
pass close beside the shrubs. Drawn at 1080p the fitted star still covers 20–30% more pixels than
the mesh (the ring measured 1.07), a third less excess than before. `k_stem_px` is the knob.
`tests/shrub_far_form_tests.cpp` holds both on the dogwood and the five profiles.

Wood UVs are metres, leaf UVs one complete image per blade. Material roles are the catalogue
name plus `/bark` and `/leaf`; recipe overrides and pack lookup use the ordinary flora path.
Motion and collision use the existing shrub contract: root part zero has no near geometry,
every sampled shoot has a parent-first part, only basal stems of radius at least 1.25 cm carry
the collider flag, none is load-bearing, and `rich` is refused for a colliding profile.
The far form rides the root and has zero bend weight. Caster policy remains the shrub policy,
including all cascades and traced shadows; no renderer pass or runtime solver state is added.
The finer motion hierarchy costs more CPU posing than the legacy shrub: the 64-instance debug
sample reaches 76,096 parts and 18.26 MB of pose tables for dogwood. The grounding page records
both the timings and their busy-machine limits; use this cost when choosing stand density.

Public API: `domain/flora/shrubs.h` exposes the profile table, lookup, range/collision checks,
and `solve_shrub_growth`. This remains inside the optional flora capability, registered through
the existing mesh generator. New names, budgets and motion coefficients live in the shared
geometry catalogue; the separate growth table refers to their IDs. `tests/shrub_growth_tests.cpp`
checks actual leaf dimensions, stream determinism, budget-independent structure, mixed mortality,
planting planes, canonical identity and baked containers. [Fixtures](../../content/test-scenes/shrubs/README.md)
exercise all five forms. No runtime placement generator, terrain-mask ecology, age simulation,
prickles/fruit or collision-aware weaving is implied.

**Legacy shrub.** The following describes the unchanged generic allometric solver.

`stems` basal stems (16) from a stool of `stool_radius_m` (0.25 m), their feet filling its disc as a
sunflower does with the stoutest at the middle, each leaning out by up to `stem_spread_deg` (28°) the
further out it stands and turning towards the light by `upturn` (0.4; negative arches the canes
back down, which is how `bramble.flora.json` is a shrub). The stoutest stem's radius is
`stem_radius_m`, or at its default of 0 the **allometric radius of the height**, 2.2 cm × (H / 4 m)^1.5
(H ∝ D^(2/3), as the broadleaf's trunk); the others are 0.55 to 1 of it and shorter by the same law.
**Every stem grows the allometric recursion** ([above](#allometry)) as a named root with `branches`
laterals along its upper 0.3 to 0.95, down to the species' twig (`twig_radius_m` 1.6 mm,
`twig_length_m` 0.45 m), and its leaves are one leaf a card at the species' size (`leaf_length_m`
0.10 m, `leaf_width` 0.8), their count `leaf_area_index` (2.5) over the footprint — so a 1 m hazel's
16 stems are twigs themselves, the 4 m default has 889 twigs over 5 orders and 9,190 cards (a
realised LAI of 2.16 over 29.4 m²), and a 5 m one 2,047 twigs over 6 orders, every card 0.10 m. The
budget's ladder is the broadleaf's at a shrub's scale (the finest wood, rows and cross-sections, the
folded classes, then the cards merged and halved, the last rows), and a stem's sides follow its girth as the recursion's tubes' do (a 6 mm cane is three sides round): on 12,000 the default is 5,655 and on its floor of 4,000, 2,059.

**Collision**: a stem whose radius at the ground is at least **`k_shrub_collider_radius_m`, 1.25 cm**
is flagged `k_structural_collider` (`structure.h`, `geometry::k_structural_collider`, 4) in its
structural row: it stops a walker and is never pushed; a thinner stem, the recursion's shoots and
the leaves are walked through and bent aside. The number is a green stem's cantilever under a
walker's 150 N push at a stride's deflection ([the understory](../experiments/understory.md#the-collision-threshold)):
a hazel's 2 to 8 cm stems stop a walker and a dogwood's thumb-thick ones do not. The default hazel's
16 stems all collide on its seed (a stem may be as thin as 0.55 × 2.2 = 1.21 cm, just under, and none drew so thin); `dogwood.flora.json` (9 mm) has none.

### The fern

`fronds` fronds (14) on the palm's crown rule at a tenth of its scale: each one's angle from vertical
`spread_deg` × √age (50°), the youngest nearly upright at the crown's middle, the oldest furthest out,
on the golden angle, rising from a ring of `crown_radius_m`, 0.75 to 1 of `frond_length_m` (0.9 m)
long with age, its rachis **arching under its weight** by `droop` × 90° (0.45), the older more. A
frond is **one spray** of cards (`build_spray_profile`, the kit's spray with a length per station):
the stipe (`stipe`, 0.22 of the frond) a ribbon of 4 mm cards on the same surface, then `pinnae`
(24) pairs of pinna cards at `pinna_angle_deg` (70°) whose length follows a lanceolate outline —
sin(π (0.15 + 0.85 u)) of `pinna_length` (0.15 of the frond), the longest two fifths up the blade.
The ladder halves the pinnae (down to three a side), never a frond: on 1,500 the default is 840
triangles. `bracken.flora.json` is three tall, wide fronds: a bracken stand is many such plants,
placed densely, which is placement's (G77).

### Ground-plant forms (G103)

The schema-v2 fern and herb controls extend the existing solvers without changing the shapes
of default or previously authored recipes. [Grounding and limits](../experiments/ground-plants.md)
record the sources, numerical choices and validation. `k_ground_plants_version` independently
invalidates fern/herb caches; other flora identities retain their existing versions.

Fern adds `arching` (false by default), `rhizome_length_m` (0–4 m, default 0) and
`dead_fronds` (0–40, default 0). The prescribed arch retains a rising stipe and turns increasingly
near the tip. Arching and dead fronds emit separate two-triangle pinnae and a narrow rachis;
their actual gaps replace the legacy connected spray silhouette. A positive rhizome extent distributes shoots along a seeded local curve instead
of one crown; it does not make a terrain placement generator. Dead fronds follow living part IDs,
lie out around the base, use `fern/dead_frond` and the recipe's `materials.skirt`, and share the
triangle cap. The ordinary frond material remains slot 0; dead fronds use slot 1.

Herb adds `rosette` (false), `petiole_length_m` (0–.4 m, default 0), `leaf_segments` (1–12,
default 1), `leaf_droop_deg` (0–90, default 0; nonzero requires at least two rows), `leaf_cup`
(0–.3, default .05, curved blades only), and `dead_leaves` (0–40, default 0). Basal leaves attach
to the root and keep their own motion parts. A flowering rosette carries the existing head or
spike on a separate scape; a nonflowering one emits no stem. A blade's nominal length excludes
its petiole and retains the existing seeded ±10% variation. Stem leaves still taper with height;
basal leaves do not. The curved blade has an ovate outline and a keeled, cupped surface.
Dead leaves have their own stream, curl near the ground, and use material slot 2,
`herb/dead_leaf` / `materials.skirt`; the flower slot stays 1 even without a flower primitive.
A rosette without leaves, dead leaves or flowers is refused.

At the same tessellation rung, adding dead organs leaves live geometry unchanged. Budget rungs
preserve every motion part
and structural row. Source caps remain 4,000 fern / 2,500 herb by default. The herb ladder reduces
curved leaf rows before petals and retains the width shoulder at its two-row floor. Explicit
insufficient fern caps fail with the required coarsest count. UVs map each blade once and map a
petiole to a narrow strip at the leaf image's base. No new shader, runtime allocation, collider,
placement contract or catalogue kind is introduced. New demonstration recipes and a standalone
scene are indexed in [content/flora](../../content/flora/README.md).

Arching ferns use two authored distance levels per frond: the fine mesh, then the same pinnae
with every fourth rachis row. All pinnae, material roles and motion attachments survive the far
cut; generic decimation is bypassed because it deleted their disconnected cards. The measured
rachis deviation supplies the transition error. At 24 pinna pairs this is 127 -> 103 triangles
per frond; at 16 pairs, 83 -> 69. This conservative floor spends triangles to preserve coverage.

Seasonal states are static recipe choices, not calendar-driven replacement of individual organs.
Creeping geometry assumes flat local support. Pinnules, veins, organ damage, terrain-conforming
colonies and a whole-plant impostor chain remain unimplemented.

### The grass tuft

`blades` blades (120) from a base of `base_radius_m` (4 cm), filling it as a sunflower does, the
inner ones upright and the outer leaning out to `spread_deg` (35°) and arching by `droop` × 90° (0.5),
the outer more — a tussock's fountain — each 0.6 to 1 of `blade_length_m` (0.45 m), `blade_width_m`
(4 mm) wide at its base with straight edges to 0.65 of its length and then a point (`build_blade`),
`segments` rows (5): 2 × segments − 1 triangles a blade. **Every blade is its own part**, so the wind
moves each and a walker parts them. `crossed` doubles each blade into two crossed strips. The ladder
drops the crossing, then the rows down to two, never a blade: 400 blades hold the 1,500 floor at
1,200 triangles.

### The herb

A stem from the root — a tube of `stem_radius_m` (2.5 mm) tapering to 0.45 of it, leaning by
`lean_deg` and straightening — with `leaves` leaf cards (8; a diamond each, widest at 0.35 of its
length, `build_leaf_card`) up its lower `leaf_top` (0.6), on the golden angle or in **opposite**
pairs each turned a right angle from the last (`opposite`, a nettle's), the lowest `leaf_length_m`
(7 cm) and the top half of it, each its own part; and `flowers` flowers, each its own part: one head
at the stem's top (`flowers` 1, `spike` 0) or a **spike** up its top `spike` share, nodding out 70°.
A flower is a fan of `petals` petal cards (16, `petal_length_m` 2 cm) at `petal_angle_deg` from its
axis (82°: a flat head; 22°: a foxglove's bell) and the wedges between them, which make the disc,
in a **flower** material of its own in the recipe's colour (`flower_red`/`green`/`blue`). The stem is
in the leaf material, two-sided, its UVs a corner of the leaf card. The ladder lowers the stem's rows
and sides, then halves the petals; never a leaf or a flower. `daisy.flora.json` is the default,
`foxglove.flora.json` a 1.2 m spike of 22 purple bells, `nettle.flora.json` a 1 m stem of 20 opposite
leaves and no flowers.

### Detail tiers

**Every flora kind has a detail tier** (the owner, 2026-10-20): a graphics preset will be able to
leave out whole kinds of plants (the detail-tiers row puts a `detail_tier` on a scene instance and a
cut-off in the render settings), so each kind says which tier it is, `engine.flora.DetailTier`:
`essential` (every preset), `standard` (all but the lowest), `rich` (the highest only). **What a
preset may drop never collides**: a kind whose instances carry a body is never `rich`, so a preset
never changes what a walker meets.

| Kind | Tier | Where it is declared |
|---|---|---|
| every tree species | `essential` | by rule (`flora_detail_tier`): a tree collides by its trunk, and a field would move every tree's pinned canonical parameters for a value that cannot differ |
| a shrub whose stems collide | `essential` (the default) | `Shrub::detail_tier`; `rich` is refused by name |
| a shrub a walker passes through | `standard` (its recipes say so) | `Shrub::detail_tier` |
| a fern, a tuft, a herb | `rich` (the default) | `Fern`/`Tuft`/`Herb::detail_tier`; any tier is allowed, since none collides |

The understory's tier is in its canonical parameters, so it is in the container's generator section
(`engine-content info` prints it) and in its source hash; `flora_detail_tier(file)` answers it for
any kind and `flora_collides(file)` says whether its instances carry a body. **The renderer honours
none of it yet**, and the scatter generator does not yet write a tier on the instances it places:
both are the detail-tiers row's, which reads the tier from here.

## The kit for companions

**What grows over a mesh rather than on the ground** — a vine's stems and leaves, a cover's moss
cushions, lichen tufts, brackets and mushroom caps — is the cover capability's ([cover](cover.md),
roadmap G76 and G78), and it is built with this module's kit through `include/domain/flora/companion.h`
(`src/companion.cpp`, 2026-10-21): `KitWriter` over a mesh and its `Motion`, `kit_begin_part` (a
motion record and a structural row), `kit_polyline_tube` (a tube along any polyline, a radius and a
bend weight a point, framed by parallel transport, its tip closed by a cone), `kit_leaf_card` (the
understory's leaf card) and `kit_dome` (a cushion, a cap, a bracket's shelf). They are thin public
wrappers over the kit's emitter, **added after everything else and changing none of it**: every
species' bytes, and `k_flora_version`, stay where they were. A companion emits the motion contract
with part 0 a root of no geometry and no part load-bearing, so the walker's collision keeps none of
it; a tree as a host offers a climber only the triangles of its colliding parts, its trunk and
load-bearing limbs (`assets::host_mesh_of`, read from sections 35 to 37).

## Materials

Every part samples a tiled PBR set, or draws the flat colour it always drew
([materials](materials.md) has the module, the pack and the container's side of it). A part's set
is, in this order:

1. **the recipe's**, when its `materials` block (`engine.flora.FloraMaterials`) names an image for
   the part — `bark` for the trunk, its collar and a tree's tubes; `leaf` for a palm's green fronds
   and a tree's leaves or needles; `skirt` for a palm's dead fronds; paths relative to the recipe;
2. else **the material pack's default for the part's role**: `palm/bark`, `palm/frond`,
   `palm/skirt`; `broadleaf/bark`, `broadleaf/leaf`; `conifer/bark`, `conifer/needles`; the understory's
   `shrub/bark`, `shrub/leaf`, `fern/frond`, `grass/blade` (a tuft's), `herb/leaf`, `herb/flower` (no recipe
   block names a flower: the pack's role or the flat colour); a species
   with no list of its own (the next ones) is `<species>/bark` and `<species>/leaf` for its first
   two materials (`flora::flora_role`);
3. else **none**: the flat colour, and one log line naming the role, once per run.

`wood` is recorded and keyed but not drawn by the living flora solver. The
[deadwood capability](deadwood.md) reuses it for exposed patches, fracture caps and hollow walls.
Runtime cutting by environment destruction remains [not yet](#not-yet).

**The UVs per part**, which decide whether the set's repeat is a transform:

| Part | UVs | Transform |
|---|---|---|
| Palm trunk, apex dome, collar of bases | metres: *u* round at the mean radius, from the spine's frame and not from each ring's turned first column (the rings' turn wanders a few degrees a ring, and a *u* that followed it would twist the bark's grain with the sum of those turns up the trunk), *v* up the arc; the dome at its own size | `1 / tile_m` |
| Palm green and dead fronds | metres: *u* along the rachis, *v* across it (0.5 at the rachis) — the material lab turns its frond sets so the image's *u* runs along the frond | `1 / tile_m` |
| Broadleaf and conifer bark (`kit.cpp` tubes) | metres: *u* round, *v* along the axis | `1 / tile_m` |
| Broadleaf leaf and conifer needle cards | the whole card per image (`build_spray`) | none: the image whole |
| The understory's leaf, pinna, blade and petal cards | the whole card per image (`build_spray`, `build_spray_profile`, `build_blade`, `build_leaf_card`); a herb's stem a corner of its leaf card | none: the image whole |

The palm's fronds are geometric leaflets on one island a frond, not cards, so their set is a tiled
surface (the lab's frond sets are "longitudinal surface samples" at a `tile_m` of 0.12 m), and they
are in metres like the bark; a palm frond texture is not one picture of a frond. The trunk's UVs
were in circumferences and a frond's in its own length until `k_flora_version` 3, which is what
moved the palm's pins (2026-10-19).

**What a set must be.** Tiled (it wraps), sides powers of two, `tile_m` the surface one repeat
covers (0.05 to 20 m), the normal map OpenGL (+Y) as the lab writes it, roughness and metallic
separate greyscale images, height carried and read by nothing yet. A leaf or needle set is one leaf
per image. Roughness alone goes in glTF's metallic-roughness slot with a metallic factor of 0 —
bark, leaves and stone are not metal, and packing a metallic channel would need image io the solver
does not have ([materials](materials.md#what-the-container-records)). `normal_scale` is glTF's
normal strength (the lab's preview strengths are 0.4 for bark and 0.25 for fronds; the pack carries
them).

**Precision.** UVs reach the GPU as half floats (geometry.md), so a *v* of 8 to 16 m has a step of
7.8 mm: above 8 m a trunk row's *v* is off by up to 3.9 mm, the same for the whole row (a row is
one *v*), which stretches or squeezes the repeat between two rows about 10 cm apart by up to 4% —
an unevenness of the bark's grain up the top of the 11 and 14 m palms, not a seam. *u* stays under
4 m (a 2 mm step). Bands in the trunk's *v*, each a whole number of repeats from zero, are the fix
if a closer look ever needs one.

**The first pack on the palm** — the lab's Bark A, Green C and Dry B through the cache, the build
times, the `.tex` sizes and what the captures showed — is in
[materials](materials.md#the-first-pack-2026-10-19).

## Foliage optics

R164 (2026-11-16; [renderer](renderer.md#foliage-lit-from-both-sides),
[the grounding](../experiments/foliage-two-sided-light.md)). Flora declares what its own thin
parts do with light from their far side, on their two-sided materials (`kit.h`, `material`): every
`leaf` and `frond` transmits 0.8 of what it reflects (`k_leaf_transmission`; a birch's
transmittance is "similar" to its reflectance, broadleaves' over the visible 0.55 to 0.75 of it),
and every `needles` card transmits 0.47 (`k_needle_transmission`; a Norway spruce needle at 560 nm
transmits 0.52 of what it reflects in its first year and 0.42 after, Hovi et al. 2022; it was 0.2,
recalled, until R164's second leg read the numbers) with 0.8 of its normals a
sphere's (`k_needle_spread`: needles stand all round a spruce's twig above and part to the sides
below, so most of a card, not all, is a cloud of normals). The container carries them in the
alpha word (`geometry::alpha_word_with_foliage`), the far levels and the chain's masked leaves
keep them, and a pack role that declares its own nonzero `transmission` or `normal_spread`
replaces them. `k_flora_version` 13 re-keys every tree.

**Every species' key carries the optics themselves** (R164-3, review B2). The ground plants
(`k_ground_plants_version`), the meadow, the alpine plants, shrub growth and regeneration key on
versions of their own, not `k_flora_version`, so R164 changed their containers' materials under
unchanged keys: an entry built before it was reused and drew its leaves as sheets lit from the
eye's side alone. `flora_source_hash` now folds the three numbers above into every species' key,
rather than five versions being bumped once, so the next change of them moves every key without
anyone having to know which families carry leaves; it moved every flora pin's section 15 once.

## The build

A palm is derived data, built once per parameter set. `flora::build_flora_container` solves the
file's palm and builds its container: one cluster LOD DAG per primitive, **each with its material's
cone setting** — the trunk's cones on, a two-sided frond's off (`build_cluster_lod` takes the option
per call, so one mesh carries both and the trunk keeps its backface culling) — merged in primitive
order, laid out in streaming pages, with the three materials, the identity and **section 34**, the
generator section: `flora`, the species and the canonical parameters, which `engine-content info`
prints as `generator` ([geometry](geometry.md)). The key is `flora_build_key`:
`geometry::cluster_cache_key` over `flora_source_hash` — `hash_bytes` of the **canonical
parameters** (the schema's JSON of the file, defaults filled in, compact and in field order, so two
files that say the same thing are one key whatever their spacing, order or spelled-out defaults),
mixed with the species and `k_flora_version` — under the LOD options, no weld, and the page target,
and combined with the **material pack's key** when the build was given a pack with roles
(`assets::generated_mesh_build_key`; the pack's manifest and never its place, G360): a palm drawn
with a pack's defaults and one drawn flat are two entries, and a build with no pack keys exactly as
before packs existed. The pack's key never enters the **source hash**. What does, beside the versions,
goes by kind (`far_bake`; G363): **the file alone** for the date palm, the willow, the orchard, the
plain `shrub`, the fern, the tuft, the herb, the meadow plant and the roots, which bake no far card,
and for the sward, which paints its own blades, so a scene that names a palm by its hash still finds
it; **the file and the bytes of its first two materials' images**, the recipe's own or the pack's,
for a regeneration form, an alpine or shrub profile, every named tree species, `broadleaf`,
`conifer`, `birch` and `ancient`, whose far cards are baked from them, unless the recipe's card
resolutions are 0. A content build hashes with the pack it builds with
([content_build](content_build.md)).

`engine-content flora <params.flora.json> <out.clusters> | --cache [--ddc <dir>] [--force]
[--materials <dir> | --no-materials]` is the command line over it ([apps](apps.md)): a named output,
or the derived-data cache entry the key addresses, skipped when it already records that source hash
and key; with a derived-data root it runs the **texture step** beside the container, so every image
the parts sample is a block-compressed `.tex` in `<ddc>/textures/` as a glTF's is
([content_build](content_build.md), [texture](texture.md)). It is the same function the
renderer reaches through the mesh-generator registry ([assets](assets.md#generated-meshes)), under
the same default LOD options and page target, so either finds what the other built.

## In a scene

A scene's mesh table names a flora file as it names a glTF — `{"name": "palm", "path":
"../../flora/date-palm.flora.json"}` — and its instances place it. The renderer's scene reader
cannot link this capability (ADR-0027), so it finds the solver through the **mesh-generator
registry** (`domain/assets/mesh_generator.h`), which `src/flora.cpp` registers "flora" into: a path
ending in `.flora.json` names it, and the reader builds the container through the derived-data cache
under the key `engine-content flora` uses, or reads the entry either of them wrote
([renderer](renderer.md), "A generated mesh in the mesh table"). A host carries the generator by
linking this capability. A build without it refuses the path with the registry's sentence, which
names `ENGINE_WITH_FLORA`.

`content/flora/` holds the default palm (`date-palm.flora.json`, every parameter spelled out) and
four variants — `-tall` (14 m), `-young` (3.5 m, a heavy skirt), `-leaning` (22°), `-old` (sparse,
drooping, no skirt). [`content/test-scenes/oasis-palms/`](../../content/test-scenes/oasis-palms/README.md)
stands twelve of them round a basin on a small dune field with a camera path that circles the grove
and walks in under the crowns: a scene to fly that needs no sample asset. Beside them,
`oak.flora.json` (a broadleaf), `spruce-tall.flora.json` and `spruce-young.flora.json` (conifers);
[`content/test-scenes/grove/`](../../content/test-scenes/grove/README.md) stands four oaks, seven
spruces and a palm on a nearly flat ground with a camera path round and into them. The second
batch's recipes are `birch.flora.json`, `birch-single.flora.json`, `birch-clump.flora.json`, `willow.flora.json`,
`orchard-pruned.flora.json`, `orchard-apple.flora.json`, `ancient.flora.json`,
`ancient-rising.flora.json` (90 m, its limbs' runs rising at 20° and more) and
`ancient-1m.flora.json`; [`content/test-scenes/elder-grove/`](../../content/test-scenes/elder-grove/README.md)
stands two ancient trees 60 m apart with four willows, eight birches and an orchard row of seven,
with a camera path from the ground up into the canopy and a walk start at a hollow. The understory's
recipes (G75) are `hazel`, `dogwood` and `bramble` (shrubs), `male-fern` and `bracken`, `hair-grass`
and `fescue` (tufts), `daisy`, `foxglove` and `nettle` (herbs), with `oak-sapling` (a 3 m broadleaf);
[`content/test-scenes/understory/`](../../content/test-scenes/understory/README.md) stands them on a
grove's floor — shrubs in the canopy's gaps, ferns and nettles in its shade, grasses and daisies in a
clearing, by three scatter layers, with foxgloves and brambles by hand — 415 instances and a walk at
eye height.

**What the first pictures taught.** The first oasis capture read as sticks: a leaflet 3 cm wide
tapering linearly to its tip is under a pixel from 25 m at 640 x 400, and a crown of them vanished
into its rachises. A date palm's pinna is linear — nearly its full width most of its length — so a
leaflet now keeps nearly its width to its last row (1 − s³ at first, straight edges since the
harness, below), and the default width went from 3.2 to 4 cm (never more than 0.9 of the gap
between two); the same frame went from 1,101 frond pixels to 3,812, and to 6,205 with the straight edges. Thin geometry still aliases at
a distance where a leaflet is a fraction of a pixel; alpha-tested cards (R65) are what fixes that
properly.

## What the harness taught

E10's judge (`tools/e10-harness.ps1`, [e10](../experiments/e10-generated-props.md)) takes GLBs, so
the palms were judged by the same measurements made by hand over the five files in
`content/flora/`: `engine-content flora` into a container, `engine-content stats` on it for the
atlas, and the container's coarse (1 px) and finest (0.05 px) cuts captured offscreen through
engine-host from one orbit camera at the harness's `-Offscreen` framing (640 x 640, the fit orbit,
shadows off, hardware raster), the visible pairs from `render.capture` and FLIP from `engine-image
compare`. msvc-debug, RTX 5090, 2026-10-17; none of it is a timing, so the machine's load does not
enter. The thresholds: 0 warnings, smallest island ≥ 1 texel of a 4096 atlas, coarse-against-finest
FLIP ≤ 0.02, coarse cut ≤ 0.75 of the finest's pairs.

| Palm | Triangles | Clusters / levels | Islands | Seam vertices | Smallest island (texels) | Collapse share | FLIP | PSNR / SSIM |
|---|---|---|---|---|---|---|---|---|
| `date-palm` (default) | 52,704 | 1,656 / 12 | 38 | 1.6% | 913,029 | 0.196 (148 of 756) | **0.0194** | 27.4 / 0.964 |
| `-tall` | 58,464 | 1,780 / 12 | 38 | 2.3% | 899,972 | 0.126 | 0.0176 | 27.2 / 0.965 |
| `-old` | 27,088 | 769 / 10 | 18 | 4.3% | 883,021 | 0.208 | 0.0098 | 29.7 / 0.980 |
| `-leaning` | 49,464 | 1,548 / 12 | 36 | 1.6% | 913,029 | 0.227 | 0.0250 | 26.5 / 0.953 |
| `-young` | 40,168 | 1,283 / 11 | 32 | 1.0% | 913,029 | 0.231 | 0.0322 | 25.7 / 0.942 |

**The crown on its spiral (`k_flora_version` 2, 2026-10-18)**, the same measurements by the same
procedure (a scratch script outside the repository; msvc-debug, RTX 5090, captures under the GPU
lock, none of it a timing):

| Palm | Triangles | Clusters / levels | Islands | Seam vertices | Smallest island (texels) | Collapse share | FLIP | PSNR / SSIM |
|---|---|---|---|---|---|---|---|---|
| `date-palm` (default) | 55,312 | 1,748 / 11 | 238 | 4.1% | 34,200 | 0.240 (192 of 799) | 0.0213 | 27.2 / 0.960 |
| `-tall` | 51,984 | 1,545 / 11 | 238 | 5.7% | 35,195 | 0.143 | **0.0176** | 27.0 / 0.964 |
| `-old` | 28,624 | 822 / 10 | 146 | 7.6% | 33,338 | 0.255 | **0.0106** | 29.4 / 0.978 |
| `-leaning` | 52,048 | 1,637 / 11 | 232 | 4.2% | 34,240 | 0.235 | 0.0283 | 26.0 / 0.948 |
| `-young` | 42,700 | 1,378 / 11 | 198 | 3.8% | 39,797 | 0.375 | 0.0385 | 24.9 / 0.924 |

The atlas and the collapse still pass everywhere: the collar's boots are two islands each (a tube
and its cut face), which is where the islands and the seam share went, and its smallest island is
still tens of thousands of texels. **The picture moved the wrong way by about a tenth**: the
default palm from 0.0194 to 0.0213, now just over the threshold with the leaning and the young palm
that were over it already; the tall and the old palm pass. The heat map puts the error where it
was — leaflets and dead fronds — and none on the collar (its boots are irreducible, so the coarse
cut draws them exactly). Bisected with a switch per change over the default palm: the boots, the
sheaths' swelling and the tightening rings each moved FLIP by less than the run-to-run spread
(±0.002 from the fit orbit following the bounding sphere); the fronds' bases on the spiral instead
of at the apex cost about 0.002, because fronds springing from a 0.4 m band overlap their
neighbours' leaflets more than fronds from one point; a deeper crown (3 top radii) and a stronger
spear (leaflets closed by half, 40° up) cost another 0.002 each, which is why the crown is two radii
deep and the spear slight. What the spiral costs is thin geometry overlapping, which is R65's
problem and not the solver's: the conclusion above stands.

**The UVs in metres (`k_flora_version` 3, 2026-10-19)**, the same procedure (msvc-debug, RTX 5090,
captures under the GPU lock, none of it a timing). Only the UVs moved, and the simplifier weighs
them (geometry.md, "What the simplifier is given"), so the DAG moved a little:

| Palm | Triangles | Clusters / levels | Islands | Seam vertices | Smallest island (texels) | Collapse share | FLIP | PSNR / SSIM |
|---|---|---|---|---|---|---|---|---|
| `date-palm` (default) | 55,312 | 1,753 / 12 | 238 | 4.1% | 59,864 | 0.242 (193 of 799) | 0.0213 | 27.2 / 0.960 |
| `-tall` | 51,984 | 1,543 / 11 | 238 | 5.7% | 74,104 | 0.144 | **0.0181** | 26.9 / 0.963 |
| `-old` | 28,624 | 823 / 10 | 146 | 7.6% | 47,306 | 0.247 | **0.0105** | 29.4 / 0.979 |
| `-leaning` | 52,048 | 1,646 / 11 | 232 | 4.2% | 59,404 | 0.245 | 0.0285 | 25.9 / 0.948 |
| `-young` | 42,700 | 1,378 / 11 | 198 | 3.8% | 53,550 | 0.350 | 0.0395 | 24.7 / 0.922 |

Every palm passes and fails where it did at version 2, FLIP within 0.001 of it everywhere; the
smallest island grew because its area is now in square metres of surface rather than in
circumferences, and no build or stats run warned. The branching species did not move (their UVs
were already in metres and their pins held), so their table above stands.

**The atlas and the collapse pass everywhere, because of the layout rule.** One island a frond and
one strip for the trunk is 38 islands for the default palm (26 fronds, 10 dead, the wall, the cap),
1.6% of its vertices on a seam (the trunk's seam column and the cap's ring), and the coarse cut
draws a fifth of the finest cut's pairs: the crown collapses. That rule was in the solver from the
first frond, because the alternative — one island per leaflet strip — puts every leaflet's border on
a seam the simplifier may not cross (geometry.md), which is the triangle remesh's failure E10's
second pass measured (coarse cuts 86–100% of the finest).

**The picture passes for the default palm and not for every palm, and the reason is thin
geometry.** The default, the tall and the old palm are under 0.02; the leaning and the young one are
not. The heat maps put the error on the leaflets and the dead fronds, not on a seam: a leaflet is
one to three pixels wide at this framing, the cluster LOD's 1 px threshold lets a coarse level move
an edge by a pixel, and a pixel is the whole of a leaflet — so a cut that moved no surface by more
than the threshold still changes how much of a crown is leaf. The whole-frame mean follows the
crown's share of the frame (the young palm is mostly crown). Two solver changes the measurements
chose, each worth a little on every palm: **straight-edged leaflets** — a long, slightly tapering
quad to the last row, then a point, so the rows between are collinear and the simplifier removes
them first without losing area (a curved 1 − s³ taper lost a quarter of every leaflet at the first
level; the default's coarse cut went from 180 pairs to 148 and its PSNR from 27.1 to 27.4 dB) — and
**trunk normals at half the scars' slope**, which took the ring bands off the coarse levels' trunks;
and the dead fronds open wider and hang less folded, which gave them area to lose gradually. What
would pass every palm is a coverage-preserving LOD for foliage — alpha-tested cards (R65), or a
threshold that knows a strip's width — not more tuning of the solver.

## Not yet

- **After G79–G81 (2026-10-22)**: the emergent megaflora's crown is too thin for its references
  (G82); the conifer had no impostor chain until G120, so a lone spruce at 60 m was specks (G83); the
  forest's frame after its spruces and birches doubled and tripled their triangles is unmeasured
  (G84). **What the two consumer games should change** (neither repo was edited): the forest stress
  test (`forest_wildlife_poc`) needs a `conifer/needles` image that is one irregular foliated shoot
  25–35% opaque with needles at least 2 texels wide at 512 — its fishbone image is 17% opaque and
  periodic, which no mip chain keeps ([conifer shoots](../experiments/conifer-shoots.md)) — and its
  birch recipes should drop `stems: 1` and `limbs: 14` and vary their seeds, so the seed draws the
  clumps (`clump_chance` 0.5 or more for a cut-over or browsed stand); the fantasy RPG's anchor trees
  (`divine-rpg`, `anchor-a`/`anchor-b`) state their runs and reaches and so get an emergent crown
  whose wood shortens nearly every limb (the lowest keeps 0.8 of its 48 m), and want
  `"habit": "spreading"` or `"mixed"` with `limb_run_m` dropped (the habit gives about 10 m) or set
  to what `ancient_limbs` says the wood keeps, revalidating their structural part ids after.

- **The sets themselves** (G60's other half): the engine reads a recipe's block and a pack's
  roles ([materials](#materials)); the palm's three roles have the lab's candidates, and the oak's,
  the spruce's and the leaf cards' have nothing yet ([content/materials/README.md](../../content/materials/README.md)
  says what the lab must make). A leaf card's set is alpha-tested since R65 — a card set is a cutout at 0.5 ([materials](materials.md), [renderer](renderer.md#alpha-tested-geometry)), and `content/test-scenes/leaf-cards/` draws the oak's with a procedural leaf — so what the cards lack is the lab's image, not the mask.
- **Wind and sway** (S66): the deform stage that reads the motion contract — plan 05 §5.15's rods,
  the wind field and the sway tiers, a slight trunk bend, fronds and branches pushed aside by a
  walker. The contract is emitted and stored; nothing reads it.
- **Alpha-tested cards** (R65): a card is an opaque parallelogram until a leaf image's alpha cuts
  it, which is also the coverage-preserving foliage LOD the palms' thin leaflets want
  ([above](#what-the-harness-taught)). The cards' UVs already give each card the whole image.
- **The interior for environment destruction**: a trunk cut by destruction needs a cross-section
  material and a cap. [Deadwood](deadwood.md) now cooks these from a static source recipe using the
  `wood` material slot; runtime destruction still needs the tube's rings, which the living solver
  has and does not keep.
- **Placement** (G55): a scatter layer naming flora files, so an oasis or a forest is a rule and
  not a list.
- **More species**: the kit's axis, tube and spray make a new branching species a structure
  function and a ladder (a pine's tufts at the branch tips, a fan palm); bark that is not rings or
  tubes (plates, fissures, a megaflora's furrows) wants displacement or the height map of a set.
- **Textures by role for the second batch**: the birch's, willow's, orchard tree's and ancient
  tree's bark tubes are UV'd in metres and their cards whole, like the broadleaf's, but which set
  each part samples (the birch's white bark, the willow's curtains, the fruit) is the materials
  work's (G60), not these solvers'.
- **The canopy's leaves ride their parts** (G73): a broadleaf's or an ancient tree's twigs are no
  longer parts of their own — there are hundreds of thousands — so a leaf card sways with the finest
  part it grows from, at that part's twig stiffness (the renderer's "leaf" class is for parts with no
  wood, which these crowns no longer have); a leaf's own flutter is a per-vertex term the stage does
  not have yet.
- **Branch-group and whole-tree impostors** (R65, R89): the merged cards of a lower rung are opaque
  parallelograms a metre and more long until alpha-masked cluster textures baked from the solver's
  own finest geometry draw them as foliage, and octahedral impostors take the far field
  ([tree allometry](../experiments/tree-allometry.md#what-the-aaa-pipelines-do-with-a-million-leaves)).
- **The understory's images** (G60): `shrub/bark`, `shrub/leaf`, `fern/frond`, `grass/blade`,
  `herb/leaf` and `herb/flower` have no sets yet ([content/materials/README.md](../../content/materials/README.md)
  says what each must be); a pinna, a blade and a petal want an alpha mask (R65) to lose their
  polygon's outline.
- **A species' leaf sets made by the engine** (G300): designed for the wetland's eight, the later stages shrubs, ferns, the meadow and the trees ([wetland leaf sets](../experiments/wetland-leaf-sets.md)).
- **The understory's placement** (G77): ferns under the canopy and grass in its gaps is a density
  field from the trees' light, which the scatter generator does not compute yet; the understory
  scene places by hand where its rules cannot.
- **Self-organising growth** (G74, proposed): bud fate by light, so crowns fill their light and
  apical control and shedding follow from age rather than from the recipe.
- **A walker on the same limb at every rung**: the collision proxy is the mesh's triangles by part,
  and between the default ancient tree's finest rung and its floor the limbs' surfaces move up to
  0.44 m (the runs 0.12 m); a proxy built from the structural table's tubes would not move at all
  ([tree allometry](../experiments/tree-allometry.md#what-it-costs)).
- **The structural table for the first three species**: the palm, the broadleaf and the conifer
  emit none, because the helper that opens their parts knows no radius and their pinned code paths
  were left alone. Adding it is a change to each solver and a new pin each.
- **A megaflora's hollows as parts**: a hollow is geometry in the trunk's part and is found through
  `ancient_hollows` from the parameters, not from the container; a structure solver reading only a
  container learns the trunk's core and not where its doorways are.
- **The palm's solver on the kit**: `palm.cpp` keeps its own copies of the f64 vector, the stream
  and the emitter that `kit.h` now holds for the branching species; moving it over is mechanical
  and must leave its pinned bytes alone.

## The trunk's skirt

**Every tree mesh the solver makes carries its stem on below its collar** (roadmap G201, stage 1 of
[a tree's base on sloping ground](../experiments/tree-base-on-slopes.md#1-seating)). A tree stands
on the ground at its origin and its stem's bottom ring is level, 1 to 7 cm above the origin, so on
a slope of angle *a* the downhill rim of radius *r* stood *r* tan *a* above the ground: 8,880 of the
forest proof of concept's 74,503 trees showed a gap over 3 cm under one side, the owner's walk of
2026-11-12. The skirt closes it for every tree, at any yaw, on ground of up to 45 degrees, with
nothing per instance: one ring straight below the stem's bottom ring at *rho* tan 45° + 0.15 m
under the origin, *rho* the bottom ring's farthest point from the origin across the level plane:
*r* + 0.15 m for a stem on the axis, deeper by its offset for a clump's stem or a leaning foot.
Straight, not flared on: the tube's flare is a smoothstep and meets its bottom ring with no slope,
and a first skirt that grew outward by a tenth below it made a crease the traced shadows drew as a
dark line round every trunk at 2 m. Open at the bottom (always under the ground: a cap would cost
triangles nobody sees), **two triangles a side**.

**It is the stem's own surface.** The skirt's vertices are appended after the tube they continue,
in the same part with bend weight zero, the same bark primitive and material, the collar ring's
normals, *u* the column's own and *v* the trunk's metres carried on below zero, so a tiled bark set
and the shading run across the collar with no band. `detail::build_skirt`
(`src/kit.cpp`, under every branching species' stem, `Emitter::skirt`) and the palm's own trunk
(`src/palm.cpp`, its emitter being its own) make it from the same numbers (`src/skirt.h`), and every
plan counts it (`skirt_triangles`) before it builds, so no tree goes over its budget for it.

| Trunk kind | What it does | Skirt (at the default) |
|---|---|---|
| The date palm | its trunk wall's foot ring, square to the leaning spine, carried straight down to one depth, so its columns differ in length | 16 sides, 32 triangles, to -0.38 m |
| The broadleaf and its profiles (maple, oak, elm, walnut, beech, ash, aspen, alder) | the trunk, the first named stem | 12 sides, 24 triangles; -0.63 m on the default, -0.23 to -0.49 m on the 10 m profiles |
| The conifer and the evergreens (pine, spruce, cedar, fir, hemlock, juniper) | the trunk, part 0 | 10 sides, 20 triangles; -0.56 m on the default, -0.29 to -0.51 m on the 10 m profiles |
| The birch | every stem of a clump, each from its own foot | 10 sides, 20 a stem (a three-stem clump on its rung, 8 sides: 48), -0.32 to -0.43 m |
| The willow, the orchard tree | the trunk | 10 and 12 sides, 20 and 24 triangles, -0.83 and -0.35 m |
| The ancient tree (megaflora) | under the buttressed foot ring, after the trunk's own normals: the `k_sink_m` metre its foot stood in was not a 45 degree slope under an 11 m buttress | 59 sides, 118 triangles, to -11.2 m |
| Not given one | the shrubs (many stems from the ground, under a metre), the juvenile trees of regeneration (a stem of a centimetre or two), the herbs, ferns, tufts and the sward | none |

**In every form a tree is drawn in.** The skirt is clusters of the trunk's own in the LOD DAG, and
no cut drops it before the tree is gone: the simplifier cannot lift its bottom ring without an error
of the skirt's whole depth, so every cut from the finest to the coarsest, and every distance form
from 5 m to 1 km, reaches the same bottom to a centimetre (`tests/skirt_tests.cpp`). The impostor
chain's star stands on the box of the mesh it bakes, which now reaches the skirt's bottom, so its
planes and its baked picture carry the stem down too. A deformed (swaying) tree's skirt is at bend
weight zero and does not move.

**What it costs.** 20 to 32 triangles a mesh (118 on the ancient tree), *sides* + 1 vertices,
in every rung and every distance form, and nothing per instance; no schema, no placement path's
change. The mesh's box reaches down by the skirt's depth, so its 16-bit grid is coarser by the
depth over the tree's height: 2 to 5 % on the 10 m profiles, 3 % on a 22 m spruce. On the tree-bases scene ([`content/test-scenes/tree-bases/`](../../content/test-scenes/tree-bases/README.md),
the tall spruce on ramps of 0, 15, 30 and 45 degrees at eight yaws) the GPU case in
`systems/renderer`'s `flora_scene_tests.cpp` reads the ids across the slope and finds nothing but
the tree and its ramp under any trunk. **The mesh less its skirt is the mesh it was**: every
pinned tree is held to its version-11 hash with the skirt stripped (`tests/skirt_support.h`), so
the skirt is the only thing version 12 moved. What it does not do, later stages do:
seating by footprint where the ground falls away under the rim faster than a plane (a tread's cut,
a bank; [the seat](#the-seat), below), the conformed foot, the laterals.

## The seat

G201 stage 2, 2026-11-12 ([renderer](renderer.md#a-tree-seated-by-its-footprint)). Every tree's
container records **what its skirt measured of the stem's foot**, section 42
(`geometry::ClusterFileSeat`, 12 bytes): `radius_m`, the farthest point of the stem's foot ring
from the origin across the level plane (every stem's, for a clump: the circle a host samples the
ground on); `rim_y_m`, the foot ring's lowest point; `skirt_y_m`, the skirt's bottom. The skirt's
emission measures them where it builds (`detail::build_skirt`, and the palm's own emitter) and folds
each stem into `Motion::seat` (`add_to_seat`: the farthest reach, the lowest collar, the lowest
bottom), which `build_flora_container` copies. Every species with a skirt carries one: the palm, the
broadleaf and its profiles, the conifer and the evergreens, the birch and its clumps, the willow, the
orchard tree, the ancient tree; never a regeneration sapling, a shrub, a herb, a fern, a tuft or the
sward, which a host never seats.

The seat is the **container's**, not the tree's shape: `k_flora_seat_version` (1) is mixed into the
container's source hash of every species that carries one, after the conifers' chain version, and
not into `flora_source_hash`, which the deadwood keys a remain by and whose trees the seat does not
change. So every tree's cache entry rebuilds once to carry its seat, and nothing a tree's mesh is
moves: its vertices, clusters and pins are version 12's (`tests/skirt_tests.cpp` holds the seat to
the skirt's own vertices). A standing deadwood remain records its own ([deadwood](deadwood.md#standing-remains-keep-their-skirt)).

## Determinism

The same parameters give the same bytes on every toolchain and at either CPU baseline: the solver
computes in f64 with IEEE `+ - * /` and `sqrt` only, contraction is off tree-wide (ADR-0035), every
sine and cosine is `det::sin`/`det::cos` (`core/math/deterministic.h`), its randomness is a
splitmix64 over the seed with one stream per part (so a draw added to the crown never moves the
trunk), and it runs on one thread. **Every draw is its own statement**: two draws in one call's
arguments are taken in the compiler's order — Clang left to right, MSVC and GCC right to left — and
that is how the first broadleaf hashed one way on Clang and another on the rest until the Linux
container caught it (2026-10-18). The default palm's mesh, the broadleaf's and the conifer's (mesh
and motion contract) are pinned by hash in `tests/flora_tests.cpp`, and the birch's, the willow's,
the orchard tree's (with and without fruit) and the ancient tree's (mesh, motion contract and
structural table) in `tests/species_tests.cpp`; a change that moves one bumps
`flora::k_flora_version` and the number in the same commit. **The trunk's skirt (G201) moved every
tree's pin and `k_flora_version` (12)** and nothing else: each pin keeps its version-11 number
beside the new one, which the tree with its skirt stripped must still hash to, so the skirt is
shown to be the only change; the palm's containers, the trees' container rows in engine-content's
`determinism_tests.cpp` and the bakes the star's box moves were re-taken with it. The second batch was added without
moving the first three's pins: its helpers are appended to the kit and change none of the old
ones' output, and its species are new members of the flora file that the canonical form of a palm,
an oak or a spruce does not carry. **The impostor chain (R89)** moved neither the solver's pins nor `k_flora_version`: its cards are appended after the mesh the plain solve makes, and its two fields (`card_bake_px`, `impostor_px`, `@version(3)`) change the broadleaf's and the ancient tree's canonical parameters and so their keys; its atlases are pinned by hash in `tests/impostor_tests.cpp`, and both trees' whole containers, chain included, by engine-content's `determinism_tests.cpp`, whose rows GCC and Clang reproduce. **The conifers' chain (G120)** moved no solver pin and not `k_flora_version` either: its cards are appended past the plain solve's mesh, `Conifer`'s two fields (`@version(3)`) move the bare conifer's canonical parameters and `k_conifer_chain_version` the evergreen profiles' keys, the test spruce's coverage-kept atlases are pinned by hash in `tests/impostor_tests.cpp` (the mask is integers from the texel's place, the fit the coverage bake's own numbers) and a pine's whole container by engine-content's `determinism_tests.cpp`. **The conifer's shoots (G80) moved the conifer's pin and not
`k_flora_version`**, for the reason the allometric crown gives next: its new fields (`@version(2)`)
are in every conifer file's canonical parameters, so every conifer key changed anyway, a version-1
recipe's included, and no other species' did. **The allometric crown (G73) moved the broadleaf's and the
ancient tree's pins and not `k_flora_version`**: it appended fields to both species (`@version(2)`),
so every broadleaf and ancient file's canonical parameters — and with them its source hash and its
cache key — changed anyway, while a version bump would have moved every other species' container
(the palm's is pinned with its identity) for nothing. Its recursion draws from one stream per shoot
(its depth-first index), and the two species' containers are pinned besides, folded section by
section, in `apps/engine_content/tests/determinism_tests.cpp` (the broadleaf at its default, the
ancient tree on a 100,000 rung, so the merged cards are in the bytes), which GCC and Clang reproduce. **The understory (G75) moved no tree's pin and not `k_flora_version`**: its kit helpers are appended
(`build_spray_profile`, `build_blade`, `build_leaf_card`), its species are new members of the flora
file that no tree's canonical form carries, and a tree's detail tier is a rule rather than a field;
the four defaults are pinned in `tests/understory_tests.cpp`, one stream a stem, frond, blade or
leaf row, every draw its own statement. **The megaflora's habits (G79) moved the ancient tree's pins and
`k_flora_version` (5)**: its limbs are a different structure, so its hash, its parts and its
container row moved, and every flora container records the version, so the palm's two container
pins and the broadleaf's container row moved with no byte of their meshes moving. The ancient tree's
new draws are each their own statement and their own streams — the limbs' layout one stream with
five draws a limb, every named segment one stream (limb × 512 + its index) with nine, the bole's
stubs one stream with five a stub, made whether or not a stub has room — and a limb shortened by
its wood is grown again from the same draws, so a recipe's tree never depends on how the sizing
went. **The birch's version 2 (G81) moved the birch's pin and no other, and not `k_flora_version`**: it appended fields (`@version(2)`), so every birch file's canonical parameters and key changed anyway; the kit's one change, `CrownSpec::droop`, is zero for every other species and adds no draw, and the broadleaf's and the shrub's pins hold (the ancient tree's moved with G79, above). The default single birch on a 400,000 budget and a three-stem clump are pinned, and a seeded clump is held to the bytes of the birch naming its count.

**Owned data.** The species' parameter types and the solver. Nothing persistent: a palm is derived
data, rebuilt from its parameters.

**Invariants.** Each checked by `tests/flora_tests.cpp`:

- every parameter at either end of its range builds a valid mesh: finite positions, indices in
  range, no degenerate triangle, primitives covering the index buffer in order;
- the mesh holds its `triangle_budget`, down to everything at its most expensive on 2,000;
- the trunk's apex stands at `height_m`, its radii at the base and where the sheaths begin are
  the ones asked to 1%, and the apex is 1.4 times the top radius; every trunk face looks outwards
  (the column's signed volume is the taper's);
- the crown is one spiral by age: the green fronds' bases one internode apart down the stem, the
  dead fronds' below them, the youngest frond within a quarter of the spread of vertical and the
  oldest past 85% of it, younger steeper; the collar a boot per frond plus the persistent bases,
  below the sheaths, out of the stem;
- each green and each dead frond is one connected surface (the components of the crown are its
  fronds), wound consistently with its normals; the crown stands above the apex and the skirt
  below it; no skirt is asked, no skirt primitive;
- a smaller budget walks down the ladder and holds, and keeps every frond;
- one seed is one palm, and another seed another;
- the broadleaf and the conifer: valid, in budget at their defaults with no rung walked and on
  every smaller budget down to 8,000 (everything at its most expensive included), two primitives
  (bark one-sided, leaves two-sided), each spray one connected surface, the motion parts the same
  bits on every rung, one seed one tree and another seed another, both pinned by hash; a file's
  species picks the solver and its canonical form carries that species alone;
- the conifer's shoots (G80): a long live branch has no needle inside two needled reaches of its
  tip, the dead branches none at all, and with no dead zone and nothing missing every branch is
  needled; a missing share and sparse whorls drop parts and leave broken stubs while every part that
  stays keeps its pivot and direction to the bit; a comb habit's needles hang further below their
  branches than a plate's; a version-1 recipe reads and solves in its budget; the new fields are
  refused out of range by name;
- the motion contract: a record per vertex, part ids dense with the trunk 0 and every parent
  before its children, every part reaching weight 0 at its root and 1 at its tip, and its weights
  an arc-length parameter (the centroids of its vertices binned by weight lie along it at the
  share their weight says, to 0.12); the same parts on every rung of the ladder; the mesh the same
  bytes whether the contract is asked for or not;
- the contract in the container: every cluster vertex's record is its source vertex's, the table
  and the stream round-trip through a file, the two sections are appended after the others, and
  with them cleared the container is byte for byte the one built before they existed;
- the birch, the willow, the orchard tree and the ancient tree (`tests/species_tests.cpp`): valid,
  in budget at their defaults with no rung walked and on smaller budgets down to their floors
  (everything at its most expensive included), the same motion parts and structural rows on every
  rung, one seed one tree and another seed another, pinned by hash, the mesh the same whether the
  contract is asked for or not; the structural table one row a part in order, radii never growing
  along a part or into a child, every load-bearing part at least its species' minimum; the birch's
  crown within 0.34 of its height of its foot, its branchlets hanging (and not with no droop), its realised LAI within 15% of the asked at full detail, on its default and on 36,000 for one to five stems, never merged there; a seeded clump byte for byte the birch naming its count, and the seed's clump share within 5% of its chance over 1,000 seeds;
  every willow curtain its own part, hanging, never under the ground; the orchard tree flat-topped
  and broader than tall when pruned and taller when free, its fruit a third one-sided primitive of
  eight triangles a fruit, and fruit a budget cannot hold refused; the ancient tree's trunk and runs
  straight to 2 mm of their structural radii, its runs in the habit's band, the lowest near level and
  none more than the habit's rise above it, load-bearing and at least a metre thick, its foot flaring
  past the core and the core exact above the buttresses, each hollow open through its doorway, closed
  at its back and floored; its habits (G79): the emergent's lowest run above 0.45 of the height and
  its crown under 0.65 of its height across, the spreading one's under 0.3 and over 1.1, the mixed
  one's high and wider than the emergent's, every habit's lowest run straight, near level and
  load-bearing, and every limb of every habit and of the forest village's anchor recipes under its
  wood's allowable stress, the anchor's lowest limb shortened; the table round-trips through section
  37 and the palm's container has none;
- the allometric crown (`tests/allometry_tests.cpp`): the same species at 8 and 32 m (the
  broadleaf) and at 45 and 100 m (the ancient tree) draws cards of `leaf_length_m` to the millimetre;
  the broadleaf at 6, 12 and 24 m has more orders as it grows, each within one of
  1 + log_Rb((R / r_twig)^Δ); the pipe rule holds at every node of the recursion to 2% at Δ 2 and 2.3
  (to 2e-7 in fact), and every terminal twig's radius is `twig_radius_m` to within one pipe step;
  the realised LAI, measured as the leaf cards' area over the convex hull of their vertices, is
  within a fifth of the field on the default broadleaf and ancient tree; a recipe setting the old
  fields (`sub_branches`, `twigs`, `leaves`) validates, builds and is capped by them; the parts are
  dense and parent-first; the default ancient tree has 625, while broadleaf counts follow the
  funded named and recursive crown allocation
  (`flora_tests.cpp`, `species_tests.cpp`); and down the ladder every rung holds its budget, merges
  no less finely than the rung above, and keeps the part list and the structural table byte for
  byte, with the load-bearing surfaces' movement between the finest rung and the floor measured;
- the understory (`tests/understory_tests.cpp`): every species' default valid, in its budget with no
  rung walked, every material two-sided but a shrub's bark, the root part 0 with no geometry and
  every other part reaching weight 0 at its root and 1 at its tip, parents first, no part
  load-bearing; on smaller budgets the same parts and structural rows byte for byte; one seed one
  plant (pinned by hash) and another seed another; the shrub's cards `leaf_length_m` at 1, 4 and 5 m
  and its realised LAI within a fifth of the field; a stem flagged a collider exactly when it is a
  stem at least 1.25 cm thick, none on a 9 mm dogwood; a fern's parts its fronds and one, its
  triangles its fronds times its stations' cards; a tuft's parts its blades and one, the most blades
  crossed and at the budget's floor; a herb's parts its root, stem, leaves and flowers, the floor
  holding forty flowers of forty petals by halving them; a rich shrub whose stems collide refused by
  name and a thin one accepted; every kind's tier and whether it collides; the tier in the
  container's generator parameters; the understory's material roles;
- a parameter out of range is refused with its name;
- a `.flora.json` in a scene's mesh table becomes a mesh with the three materials through the
  cache — a hit the second time, the same clusters built in memory — and the oasis scene's first
  frame, captured offscreen, has its crowns' pixels green and its trunks' brown, the crowns above
  (`systems/renderer/tests/flora_scene_tests.cpp`);
- the default palm hashes to the committed number, and so does its container
  (`geometry::cluster_file_hash`, whose clusters are the other half of a palm's bytes); the
  trunk's clusters carry cones and no frond's does; the container records its identity and the
  generator section; the canonical parameters are the same for every spelling of one file;
- [materials](#materials), over a stand-in set the test names and a pack it parses in memory: the
  bark takes the recipe's images as the recipe spelled them, the fronds the pack's role (absolute,
  at the pack's repeat), the skirt nothing and its flat colour; roughness alone in the
  metallic-roughness slot with metallic 0; a transform of `1 / tile_m` on the parts in metres and
  none on a leaf card; a texture record per image; the pack in the build key and not in the source
  hash; the images and transforms through a file and back; a set's numbers out of range refused;
  with no block and no pack, no image at all. And through the renderer: the same palm loaded from
  a scene with a pack directory beside it builds its six images into the cache's textures
  (`flora_scene_tests.cpp`).

**Public API.** `include/domain/flora/palm.h` (the solver: `palm_in_range`, `solve_palm`,
`PalmReport`), `include/domain/flora/trees.h` (the branching species: `broadleaf_in_range`, `conifer_in_range`, `birch_in_range`, `willow_in_range`, `orchard_in_range`, `ancient_in_range`, `solve_broadleaf`, `solve_conifer` (and since G120 `solve_conifer_chain`), `solve_birch`, `solve_willow`, `solve_orchard`, `solve_ancient`, `TreeReport`, and the allometric crowns' structure: `CrownShoot`, `broadleaf_crown`, `ancient_crown`, `birch_crown`; the birch's `solve_birch_chain` and its seeded stem count, `birch_stems`), `include/domain/flora/understory.h` (the understory: `shrub_in_range`, `fern_in_range`, `tuft_in_range`, `herb_in_range`, `shrub_collides`, `k_shrub_collider_radius_m`, `solve_shrub`, `solve_fern`, `solve_tuft`, `solve_herb`), `include/domain/flora/motion.h` (the motion contract: `Motion` with its `structure`, `MotionPart`,
`k_trunk_part`, `encode_bend_weight`, `decode_bend_weight`, `motion_records`), `include/domain/flora/structure.h` (the structural table: `StructuralPart`, `k_load_bearing`, `k_straight`, `k_collider`, `structural_point`, `structural_radius`, `load_bearing_min_radius`, `Hollow`, `ancient_hollows`), `include/domain/flora/flora.h` (the capability: `k_flora_version`,
`k_species_date_palm`, `k_species_broadleaf`, `k_species_conifer`, `k_species_birch`, `k_species_willow`, `k_species_orchard`, `k_species_ancient`, `k_species_shrub`, `k_species_fern`, `k_species_tuft`, `k_species_herb`, `solve_flora`, `flora_detail_tier`, `flora_collides`, `read_flora_file`, `canonical_flora_json`, `flora_source_hash`,
`flora_build_key` (with the pack), `flora_role`, `apply_flora_materials`, `build_flora_container`
(with the pack, and a branching species' `TreeReport`)). The mesh generator "flora" registers from `src/flora.cpp` and takes the pack from
the host's `assets::MeshGeneratorInputs`.

**Depends on.** `base`, `containers`, `math`, `hash`, `json`, `schema`, `assets`, `geometry`,
`materials` (the sets), `texture` (the records saying how each image is built), `flora_schemas`.

**Testing.** `tools/dev.ps1 test -Filter flora`.

**Performance notes.** No hot path: the solver runs once per parameter set at content-build time,
in milliseconds for the default palm. What a palm costs to draw is its cluster DAG's.

## Capability contract (ADR-0027)

This is a capability: it was added without editing `core/`, `foundation/`, the render graph,
the scheduler, or another capability, and it can be removed from the build the same way.

| Registration point | This capability | Status |
|---|---|---|
| Capabilities it requires | none | this capability stands alone |
| Component and event types | `domain/flora/schemas/flora.schema`: `Palm`, `Broadleaf`, `Conifer`, `Birch`, `Willow`, `Orchard`, `Ancient`, `DetailTier`, `Shrub`, `Fern`, `Tuft`, `Herb`, `MaterialSet`, `FloraMaterials`, `FloraFile` | parameters, not components: a palm has no runtime state |
| Tick scheduler entry | none | the solver runs at content-build time and has no tick |
| Render-graph passes | none | a palm is a cluster mesh like any other |
| Content-build derived step | `engine-content flora`, the mesh generator "flora" | [the build](#the-build): keyed by the canonical parameters, the species and `k_flora_version` |
| Protocol methods | none | not needed |
| Tunables | none | everything the solver reads is a parameter of the file |
| LOD policy | the cluster DAG's | a palm is one mesh; distance is the DAG's |
| Determinism | the same bytes on every toolchain | [above](#determinism) |
| Zero cost when unused | nothing runs unless something asks for a palm | plan 11 §11.10: absent work |
| Tests and size table | `tests/flora_tests.cpp`, `tests/species_tests.cpp`, `tests/allometry_tests.cpp`, `tests/understory_tests.cpp`, `tests/size_table.cpp` | written |
| Bench | none | no hot path |
| Removal proof | `ENGINE_WITH_FLORA`, off in the minimal build | works |

**Removing it.** `cmake --preset msvc-minimal` (or `-DENGINE_WITH_FLORA=OFF`) drops the
module, its schema types and its tests; the module disappears from `build/<preset>/modules.json`
and is listed there under `disabled_capabilities`. Everything else must still build and pass.

## Species maturity

G88 adds `aspen` (Populus tremuloides), `fir` (Abies balsamea), `hemlock` (Tsuga canadensis),
and western `alder` (Alnus rubra). They share the branching/evergreen structures and append
stable motion species IDs. Materials use `<species>/bark`, then `/leaf` for aspen/alder and
`/needles` for fir/hemlock. Defaults remain static reference trees.

All twenty non-megaflora tree kinds accept maturity controls in the recipe's `tree` block:

```json
{"species":"hemlock","tree":{"seed":17,"age_years":400,"site_quality":0.3,
 "growing_space":0.4,"vitality":1,"height_m":0,"trunk_radius_m":0}}
```

Build it with `engine-content flora tree.flora.json tree.clusters --force`. These are recipe
fields, not additional CLI switches. `age_years` is 0 (disabled, the default), or 1–2000 stem
years; aspen clone age is not stem age. The year limit is an authoring safety bound, not a claim
that all species live that long. Source-checked species scales and the authored equations are
in [tree maturity](../experiments/tree-maturity.md).

- `site_quality` .05–1.5 (default 1) controls growth rate and size potential.
- `growing_space` 0–1 (default .5) controls crown spread, lower branch retention and girth.
- `vitality` 0–1 (default 1) controls live-tree foliage vigor, independently of age. Zero means
  severely sparse living foliage (15% target, native minimum card/LAI floors; palm 25%), not a dead
  or leafless tree. Conifers also gain dead lower branches as vigor falls.
- Positive `tree.height_m` (.35–60 m) and `tree.trunk_radius_m` (.003–2 m) override final woody
  dimensions without resetting age. Native legacy upper bounds still apply: birch 30 m/1 m,
  willow 25 m/2 m, orchard 12 m/1.5 m, palm 30 m/1 m. Crown and leaf tips can extend above nominal
  woody height. Zero uses the species envelope; in a legacy recipe its native dimensions are
  the potential/reference dimensions instead. The existing native seed remains authoritative.
- `tree.crown_base` is a final crown-base override for branching/conifer/birch forms;
  willow/orchard retain their native fork-height contract, and palm its crown at the growing point.
  `tree.crown_scale` multiplies spread; individual broadleaf blades retain species dimensions.
  Native legacy budgets and bake settings remain authoritative; named profiles use `tree` budgets
  and bake settings, as before. Age zero leaves maturity controls dormant.

Young trees have fewer scaffold branches/whorls, stronger leaders, short shoots and narrow crowns.
Older crowns broaden, their apical control weakens in branching forms, load/support bounds still
apply, and wood relief grows. Old broadleaf crowns put shoots farther inward on existing limbs.
Birch keeps its native clump and drooping-branchlet rules; willow its curtains; orchard its pruning
choice and no fruit below five years; palm develops girth early and then grows taller without
invented cambial thickening. A suppressed old tree can remain small and retain healthy foliage.
These are independent deterministic content builds, **not temporally persistent branch lineage**.
No per-frame work or neighboring-tree simulation is added; G74 stays open.

The native solver minimum height is now .35 m and minimum stem radius .003 m. Small conifers
use subordinate branch/tip radii rather than adult absolute floors; small willow/orchard scaffold
length floors follow height. Load-bearing flags still require the published radius threshold.
The broadleaf/birch stem-tip density correction intentionally improves age-zero defaults too:
the redundant extra tip crown is removed. G129 makes taper follow the outgoing branch areas:
coincident outlets are accounted for together, and unbranched spans taper slowly. Substantial
stems retain an explicit upper leader along the original stem path. Being the highest or
thickest lateral does not make a branch the continuing trunk. Lateral support is weighted by
squared axis length, an authored crown-area proxy. The leader shares that same initial budget
and retains at least the species' `leader_share` of the final fork's radius-power allocation;
using its short remaining stem length alone made it too thin. This is a species-controlled
architectural rule, not a measured universal percentage by height. Its own smaller recursive
crown branches toward twig scale; it receives neither a second full-trunk budget nor a phantom
terminal spike. Fine saplings retain their existing paths.

Large lateral bases sweep out of supporting wood; small shoots have compact attachments.
The upper leader shifts smoothly away from the final off-take to form an asymmetric fork;
opposing outlets cancel that shift. Descendant shoots grow along the resulting axis.
The visible stem/leader overlap fits the child's actual section; only its hidden cap is inset
inside that polygon and bound to the matching ring's wind transform. Existing ring budgets
sample the junction; one extra named upper axis is included in the budget ladder. Fine folded
shoots retain a two-ring approximation.
See [the grounding and limitations](../experiments/tree-branch-taper.md). The scoped
branch-taper version invalidates these species' shapes and baked LODs; other architectures
keep their keys. The footprint used for allocation has a four-leaf-length-squared sapling floor.
Cache version 10 invalidates old meshes;
the canonical identity records maturity fields for age-enabled legacy recipes as well as profiles.

### Broadleaf blade dimensions (G91)

Named maple, oak, elm, beech, walnut, ash, aspen and alder use independently
researched emitted blade length and width, while preserving the existing
allocation dimensions, terminal leaf counts, attachment spacing and triangle
plan. Small trees through 3 m retain their previous leaves; a smooth 3–8 m
authoring blend reaches the adult envelope. Leaves never keep growing with tree
height beyond that. Walnut/ash dimensions refer to leaflets. Birch and willow
already have dimensions within or near their researched ranges and retain them.
The generic broadleaf and orchard remain authored legacy forms. See
[leaf sizing](../experiments/tree-leaf-sizing.md) for sources, spacing equations,
material limitations and validation. Cache version 11 rebuilds source meshes and
their geometry-fitted foliage bakes.

### Exposed structural roots (G92)

Roots are an optional separate asset, `species: "roots"` with a `roots` parameter
block, using the same flora cook and bark material block as a tree. Existing tree
recipes, canopy bakes and cache identities do not change. `k_roots_version` keys
this asset independently. The grounding and authored numeric choices are in
[surface roots](../experiments/tree-surface-roots.md).

`Roots.enabled = false` removes all added roots. Stem radii through 4 cm also
emit none; the authored size blend reaches full root expression at 25 cm. This is
a visual size policy, not an age/development law. `roots_for_tree` copies seed and
the resolved maturity/profile dimensions cheaply, preserving the caller's site controls.
Pass bind_stem=true as the fourth argument to solve once and sample its actual lower trunk.
Cache/copy that bound result per shared tree
recipe; do not solve it for every placement. Consumers with an already solved tree can call
fit_root_stem(mesh, motion, roots, error) to bind only the boundary. For a multi-stem clump, cook/place roots at each stem
base; the helper's birch size describes one stem. The ancient helper estimates
crown reach as 35% of height; override it for a particular fantasy crown. The existing tree flare remains
when these separate roots are disabled.

`max_radius_m` caps the footprint (0: crown radius). Optional `bounds` names a
local x/z planting rectangle; `exclusions` are circular obstacle footprints.
Both include root width, and exclusions test connecting segments too. Insufficient
space produces no root geometry rather than stretching, floating or crossing a wall.
These controls constrain the visible asset; they are not claims that actual urban
tree roots stop at paving.

`ground` is an optional row-major grid of local terrain heights: 2..513 rows and
columns, 0.03125..4 m spacing, heights within +/-1000 m. Absent explicitly means a
flat local site. Supplied grids never extrapolate at their boundary.
`sample_root_ground` builds this grid from `scene_gen::Ground`, a f64 world
position, yaw and positive uniform scale. Fit and place roots with the same
transform as the tree; changing terrain, location, scale or orientation requires
resampling and recooking. Heights and constraints participate in the cache key.

The source carries primary roots and subordinate laterals, with smooth taper,
irregular heading and varying exposure. End rings are buried below sampled terrain;
a steep break terminates a path early and sinks its tail. A finite heightfield
cannot describe overhangs or unsupported rock bridges. The default 12,000-triangle
source budget chooses eight or four sides while retaining all terrain stations.
If four sides still cannot fit, the cook names the insufficient budget. Root
length, width and count do not inflate when detail is reduced. Primary roots reinforce upward
near the stem. The optional resolved stem adds a flared, lobed collar with a buried foot;
its triangles are identical in both LODs and count against the same budget. If constraints
cannot contain the whole collar, it is omitted. Standalone old recipes without a stem get
the swept root ridges only. The junction overlaps the trunk; it is not a Boolean union.

The rigid mesh has its own two-level authored hierarchy: full sides and four sides,
with all terrain stations and buried endpoint vertices preserved. No canopy
impostor or generic decimation is involved. Roots have zero bend weights and
flagless structural rows; the geometry catalogue marks them as rigid (`motion: none`),
so they allocate no wind poses. They are non-colliding standard detail. A consumer can
omit them from distant placement tiers. `RootReport.exposed` and `root_covers`
provide a conservative exposed-wood footprint for the consumer's grass mask cook.

`solve_roots` returns success with empty mesh/report for off, small or fully
constrained sites. **Omit the root placement in that case.** The container cooker
rejects empty roots with that instruction, rather than manufacturing an invisible
triangle. Grass masking, automatic roots for every Forest placement and runtime
terrain edits are consumer integration, not implicit side effects of a tree recipe.
What replaces that (a skirt under every trunk, a foot conformed to the slope, roots shared by a mesh's instances) is designed and not built: [a tree's base on sloping ground](../experiments/tree-base-on-slopes.md) (G201).

Minimal flat-site companion recipe:
```json
{
  "species": "roots",
  "roots": {
    "species": "oak",
    "seed": 17,
    "trunk_radius_m": 0.45,
    "crown_radius_m": 6,
    "max_radius_m": 1.5,
    "bounds": {"min_x_m": -1.5, "min_z_m": -1, "max_x_m": 1.5, "max_z_m": 1}
  }
}
```
Cook it with `engine-content flora roots.flora.json roots.clusters` and place
at the tree origin. Copy the tree's explicit `materials.bark` for matching bark.
For sloped terrain, populate `ground` from the actual placement's surface first.

For a terrain-aware C++ content consumer (error handling abbreviated):
```cpp
flora::Roots site;
site.enabled = placement_wants_roots;
site.max_radius_m = planting_radius;  // 0 uses the resolved crown reach
if (site.enabled && flora::roots_for_tree(tree_recipe, site, error, true)) {
  flora::RootGround patch;
  const f32 reach = site.max_radius_m > 0
      ? std::min(site.max_radius_m, site.crown_radius_m) : site.crown_radius_m;
  if (flora::sample_root_ground(ground, tree_origin, yaw, scale, reach, .25f, patch, error)) {
    site.ground = std::move(patch);
    assets::MeshData mesh;
    flora::Motion motion;
    flora::RootReport report;
    if (flora::solve_roots(site, mesh, motion, report, error) && !mesh.indices.empty()) {
      // Use report.exposed/root_covers while cooking the grass mask.
      flora::FloraFile recipe;
      recipe.species = "roots";
      recipe.roots = std::move(site);
      recipe.materials = tree_recipe.materials;
      // Cook recipe with build_flora_container, then place at the tree's exact transform.
    }
  }
}
```

For very large crowns, choose grid spacing so `ceil(2 * reach / spacing) <= 512`,
or explicitly limit exposed reach; the sampler reports oversize patches rather
than silently coarsening the supplied terrain. The example solves once to determine
whether a placement exists and to collect the grass mask; the container cook solves
again. This is cold authoring work. Cache the resulting recipe/container per site,
and omit or stream out distant root placements instead of recooking each frame.

## Additional tree profiles and seasonal design (G113/G114)

Basswood, black_cherry and sycamore use the shared branching, maturity and leaf-placement path;
see [grounding](../experiments/tree-species-expansion.md). Seasons remain
[a proposed later pass](../experiments/tree-seasons.md), with matched material/retention LODs required;
no seasonal runtime API is implemented.

A CLI cook can bind the same resolved surface without a custom consumer:

    engine-content flora site-roots.flora.json roots.clusters --root-tree oak.flora.json

The tree path is resolved from the command's working directory. The bound boundary is recorded in
the container generator parameters/key; neither input file is rewritten. Reuse matching bark
materials and the tree placement transform. The optional stem recipe holds 3..33 rings and
8..128 angular sides with a duplicate seam; the helper emits 9 rings and 32 sides.

Ancient megaflora retain their own authored buttress fins and hollow/village openings.
The new fitted ring collar is refused for that species because it would bridge those features.
Their standalone roots and the inexpensive dimension helper remain supported.
The [wetland capability](wetland.md) reuses the public companion shape kit, motion records and CPU impostor baker for eight new forms. Its profiles are separate; existing flora output is unchanged.
