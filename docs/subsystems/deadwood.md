# deadwood (domain, capability)

**Purpose.** Cook tree remains from an existing species recipe, retaining its geometry and
parameters. The six `RemainKind` values are `fallen`, `snag`, `snapped`, `stump`, `log`, `limb`.
The [grounding page](../experiments/deadwood.md) distinguishes forestry observations from authored
defaults and states every approximation. G101 is implemented and validated; owner visual acceptance
remains separate from the automated checks.

**Owned data.** `engine.deadwood.DeadwoodFile`, its support capsules and the pure solver. It imports
`engine.flora.FloraFile` and `RootGround` rather than creating another species/terrain vocabulary.
The source tree is never modified. A `.deadwood.json` registers the `deadwood` mesh generator.

## Recipe and pose

```json
{
  "tree": {"species": "oak", "tree": {"seed": 17, "height_m": 12}},
  "kind": "fallen", "seed": 41,
  "pitch_deg": 90, "roll_deg": 25, "yaw_deg": 10,
  "branches": 1, "foliage": 0.6, "bark": 0.8
}
```

`tree` is the complete existing flora recipe, including its species-specific legacy blocks,
maturity controls, seed and material sets. `branches` and `foliage` are independent 0–1 retention
controls; omitted/-1 selects the kind's default. Complete connected leaf units are retained or
removed: individual blades in modern trees, connected sprays in older representations. A missing
branch drops its descendants. `source_part` selects the root of a detached limb; a bad part is
refused. Part IDs come from the source recipe and can change when that recipe changes.

`start_m`/`end_m` select an axial interval. Snapped stems and stumps expose an irregular cross-section;
logs expose both ends when a positive start is given. `splinter_m=0` is a flat cut. The source
mesh's tessellation bounds fracture detail. Partial bark loss subdivides source faces once and
refines contour faces up to two more levels, then clips a continuous elongated UV field into bark, a dark fractured edge and exposed wood. It
does not switch entire source triangles, or model separate bark thickness. Physical end caps and hollow walls are completed before partitioning materials, so UV seams cannot create false closure surfaces. Coverage is a field
threshold rather than an exact area percentage. `hollow` adds an inward wall and annular end
rims for bole-only logs/stumps. `collapse` compresses a horizontal log and opens a hollow roof.

The cook applies roll about the source axis, pitch about x, then yaw about y. Detached limbs
first align their selected source axis to y. **The resulting mesh already has that pose.** Place it
at the site's origin without applying its angles again. Translation is a normal scene `WorldPos`;
no absolute world coordinates enter source geometry. For a differently tilted or supported copy,
cook a new recipe so its underside damage follows that pose. Yaw-only reuse on identical flat
terrain is possible when support data rotates with it; arbitrary terrain requires a new cook.

`ground` is an optional local heightfield in the posed frame; absent means `ground_y_m`'s plane.
The cook does not extrapolate. `settle` puts the retained bole against that ground; `lift_m` then
adds height, or is the origin height when settling is disabled. Underlying branches bend in a
bounded quadratic shape and are clipped before contacts they cannot clear. Their children inherit
the parent's fitted displacement. A newly clipped fracture can still intersect even when the
original vertices clear; that branch is then removed at its attachment with its descendants.
Ground/support penetration remaining in the bole or finished caps is an error.

`supports` supplies capsules for other tree trunks or limbs in the same local site coordinates.
`require_support` additionally rejects a pose that touches none. This validates authored leaning
poses; it does not solve the lean angle, discover a scene tree or simulate a fall. Wood surface
samples are vertices and edge midpoints; foliage units are rejected by vertex contact. Narrow
obstacles require sufficient source tessellation. The [lean study](../../content/test-scenes/deadwood/README.md#tree-to-tree-lean)
places an 8 m damaged oak against a visible 12 m oak. Its capsule is authored from the support's
trunk section at the upper-bole contact; a regression also checks the actual supporting mesh.
The source support remains a separate tree. Move or resize it and recook the lean recipe.

## Geometry, materials and collision

The cook clips source triangles and closes boundary loops with exposed wood. A hollow instead
duplicates inward-facing wood and joins the boundary rims. Original overlapping tree joins remain
overlapping; this is not a watertight Boolean union of the entire source tree. New normals and UV
islands cover cut faces. Bark/foliage retain source UVs; inner wood and caps use metre-based UVs.

`tree.materials.bark` and `leaf`, and the source species' pack roles, are reused. The final three
material roles are longitudinal `wood`, transverse `end_grain` and `bark_fracture`.
`tree.materials.wood` explicitly overrides all three. Otherwise the species' corresponding pack
role wins, with `<species>/wood` as the generic fallback for the two new roles.

Without an authored set, version 2 bakes native sRGB colour, tangent normal and packed roughness
maps into the container, only for roles used by geometry. The normal map is +Y up the image (green
`+dh/dv`) since version 4, the engine's one tangent-space convention (R202,
[tangent-space convention](../experiments/tangent-space-convention.md)); versions 2 and 3 baked it
+Y down, which the resolve read the right way up only while its own frame was turned over too. `surface_resolution` is 512 by default,
power-of-two 128–1024, or zero for flat debug materials. Source axial UVs orient side fibres;
solid caps share one centred planar island per fracture, in metres. A shared end-grain texture
encloses the largest cut, so branch rings retain metre scale. Subpixel rings fade out. Longitudinal
splits on a collapsed roof use fracture grain, not transverse rings.

`decay` (0–1, default 0) and `decay_pattern` (`fibrous` or `cubical`) alter exposed surface pigment,
roughness and relief, independently of hollowing/collapse. Species selects the wood anatomy group
and palette, never the decay fungus. These are authored appearance approximations; normal relief
does not change silhouette or collision. See [surface grounding](../experiments/deadwood-surfaces.md)
for numbers, resolution costs and limitations. Generated image payloads remain in cooked containers
outside the repository. All three exposed roles retain wood collider eligibility.

Each material builds its own normal cluster DAG, with cones only for one-sided surfaces. Paging,
the 16-bit grid, normals/cones and texture records follow the standard geometry/material path.
The container keeps two parentless motion parts with zero weights: wood is a collider, foliage is
not. It keeps the source catalogue species to use existing eligibility rules. The rendered pose
is fixed, though the existing renderer still allocates two pose records and treats it as flora;
eliminating that cost requires a shared rigid-collider motion policy and is not silently assumed.
Collision uses the normal welded DAG cut at 5 cm. A cover host sees wood, not leaves; the cover
capability produces its own section-40 mask when a companion is cooked over the remains.

## Standing remains keep their skirt

G201 stage 2, 2026-11-12 (`k_deadwood_version` 3; [flora](flora.md#the-trunks-skirt)). The source
tree's stem goes on below its collar as a skirt, so a tree on a slope meets the ground on its
downhill side. A remain cut at `start_m` kept only the part of it above `start_m`, which for a
standing remain cut at its base is none: a snag or a stump on a slope showed the gap the skirt
closed on the living tree. A **standing remain** (a `snag`, a `snapped` stem or a solid `stump`,
upright: pitch 0, no hollow, cut from the trunk) now cuts its wood's foot underground, at the
skirt's depth under `start_m` (the source's seat, frame-relative, and a millimetre past it), with no
fracture there; what stands above the ground is the remain it was, and its settling still reads the
bole above `start_m` alone. Its container records a seat (section 42, [flora](flora.md#the-seat)):
the posed foot's farthest reach under the old collar, the settled collar's height and the skirt's
bottom, so a host seats it on ground falling faster than the skirt reaches as it seats a tree
([renderer](renderer.md#a-tree-seated-by-its-footprint)). A fallen log, a limb, a hollow stump and a
remain pitched over keep no skirt and record no seat.

## Budgets and distance

The source tree selects its own detail through its existing recipe/profile budget. The remains
recipe additionally caps **all emitted source triangles**, including caps and inner walls. Initial
defaults: stumps 8,000; logs 20,000; detached limbs 60,000; snags 100,000; full falls/snaps the source
count plus 16,384 closure triangles. Explicit caps are 128–4,000,000. These are provisional and
adjustable. Exceeding one fails with the count; it never silently removes a structural branch to
meet a graphics budget. Reduce source detail or increase the explicit cap.

Near and far geometry use the DAG's projected-error cut. A consumer can use
`geometry::extract_lod_form` for ring assets. No new far impostor is claimed: using the living
tree's canopy bake after damage would resurrect missing branches/leaves. Fresh leafy falls retain
the generic foliage cut and need a damage-specific bake if large distant populations require it.
The version-1 6 m fresh-oak fixture had 10,586 triangles, 561 DAG clusters and nine levels. At 20 m/960x640,
its normal 1 px cut drew 198 clusters; coarse-versus-finest FLIP was .000487 at 20 m and .001269
at 60 m. This is sufficient for the fixture, not a large-population impostor claim. See the
[measurement table](../experiments/deadwood.md#validation-and-measurements).
All cascades and traced shadows follow the source species policy. Pair/shadow acceptance belongs
to scene measurements, not a source-triangle assertion.

## Public API and invariants

`domain/deadwood/deadwood.h`: `read_file`, `in_range`, `canonical_json`, `source_hash`, `solve`,
`build_container`, `Report`, `k_deadwood_version`. Schema comments carry field units/ranges.
**The key** (`source_hash`) is the file's canonical JSON, `k_deadwood_version` and the source
tree's parameters (`flora::flora_source_hash`), and for a dead conifer the conifers' needle-card
version too (`flora::flora_needle_card_version`, G203's third leg, 2026-11-15): a dead conifer
keeps a share of its needle cards, the tree's parameters do not say which cards those are, and
when the cards were folded a dead spruce's entry would otherwise have answered with the old
ones. Every dead conifer's entry rebuilds once for it; no other dead tree's key moved.
The canonical JSON leaves out the source tree's `share_atlases` and its `atlas_class_step` (G230): a
remain draws no baked card, so a world that turns sharing on keeps every remain's key.
`engine-content build asset.deadwood.json out.clusters` and scene mesh paths use the registry.

- Same canonical recipe gives the same mesh/container across supported toolchains.
- Damage never edits source geometry or moves the living tree's hash pins.
- Pose, terrain, supports, source version and damage version participate in cache identity.
- A failed solve leaves mesh and motion empty; bad input, uncovered ground and insufficient
  budgets are named refusals.
- Foliage is optional independently of branch retention; zero means zero foliage triangles.
- All weights are zero, so contact damage cannot drift under runtime wind.

## Capability contract

Scaffolded by `tools/new-capability.ps1`; optional `ENGINE_WITH_DEADWOOD`, requiring optional flora
through `engine_capability_requires`. No core, foundation, scheduler, render pass or other solver
implementation changes. Hosts link the registry module conditionally. The schema library imports
flora through a local schemac command, generating only deadwood types. Public reads from flora are
`solve_flora`, recipe validation/canonicalization, material application and motion-record mapping.
No tick, frame allocation, socket, model invocation or external service. Unused means no cook.

## Testing and limitations

`tools/dev.ps1 test -Filter deadwood` exercises all forms, contact, independent leaf/branch loss,
hollows, collapse, deterministic repetition, source preservation, validation, cache identity and
container/host eligibility. Required handover runs the affected Windows set and matching Linux
Clang container; source hash pins and capture results live on the grounding page. The source
tree's skirt ([flora](flora.md#the-trunks-skirt), G201) moved both container pins and the litter's
twig and tangle: the source key carries `k_flora_version` 12, and a bole cut from `start_m` 0 keeps
the few centimetres of skirt between the origin and the collar ring. A standing snag or stump keeps
no more of it than that, so on a slope it shows the gap the living tree no longer does.

Not yet: dynamic falls, decay over time, species-calibrated deadwood mechanics, automatic leaning
pose search, root plates/soil clods, loose bark strips, subtriangle collision guarantees, bespoke
damaged-tree impostors, and automatic POC placement. The POC repository is read-only to this work.
