# test-scenes

[Regeneration specimens](regeneration/README.md) show seven juvenile tree/shrub species and
seedling groups, suppressed saplings, broken leaders, browsing and obstacle deflection.

The versioned scene corpus of [04 §4.8](../../docs/plan/04-renderer.md#48-reference-renderer-and-objective-optimization): the scenes the real-time path is compared against the reference path tracer on, and the per-scene error each comparison is allowed. `tools/ci/reference-compare.ps1` runs every file here through `render.evaluate` and fails when a scene's FLIP exceeds its threshold. See [renderer](../../docs/subsystems/renderer.md#reference-renderer) for what the reference is and [apps](../../docs/subsystems/apps.md) for the method.

**One file is one scene, and it holds everything about it**: what to load, what to draw it with, where the camera is, how many samples the reference spends, and how far the two pictures may differ. Splitting the threshold into a second file beside the scene was the other option and it buys nothing: a threshold is a property of *this scene at this resolution from this camera*, and a scene whose camera moved needs a new threshold in the same commit.

```json
{
  "format": "engine.test-scene.v1",
  "name": "flighthelmet",
  "description": "one Khronos FlightHelmet: textured dielectrics, metal buckles, normal maps",
  "requires": ["content/samples/FlightHelmet/FlightHelmet.gltf"],
  "load": { "mesh": "content/samples/FlightHelmet/FlightHelmet.gltf" },
  "settings": { "raster": "hw", "shadows": "rt" },
  "orbit": { "distance": 22 },
  "width": 640, "height": 480, "frame": 0,
  "reference": { "spp": 1024, "bounces": 3, "batch": 32 },
  "thresholds": { "flip_mean": 0.10, "flip_p95": 0.30 }
}
```

| Field | What it is |
|---|---|
| `requires` | files that must exist for the scene to run, relative to the repository root. A missing one **skips** the scene rather than failing it: the Khronos samples are fetched by `tools/fetch-samples.ps1` and git ignores them, so a fresh clone has none of them. |
| `load` | merged into `render.load`'s parameters — `mesh`, `scene`, `grid`, `grid_instances`, `ddc`, `cache`. |
| `settings` | `render.load`'s `RenderSettings`. **The reference traces the acceleration structures the real-time frame builds**, so a scene has to ask for settings that build them: `"shadows":"rt"` (or `"raster":"rt"`). |
| `orbit` / `camera` | the camera, in either of `render.evaluate`'s two forms. |
| `width`, `height`, `frame` | the resolution the comparison is fixed at, and the frame number that positions the orbiting lights. |
| `reference` | `spp`, `bounces`, `finest`, `seed`, `batch`. The samples are chosen from the measured noise floor ([renderer](../../docs/subsystems/renderer.md#reference-renderer)). |
| `thresholds` | `flip_mean` and `flip_p95` the comparison must stay under. |

**The thresholds are large, and that is the point.** The real-time path has **no global illumination at all** — one hemisphere ambient term where the reference integrates a hemisphere and carries light that bounced off the rest of the scene — so the two pictures cannot meet, and a threshold set where they would meet would only mean "this gate never passes". They are set from today's measurement with margin, and what they catch is a **regression**: a change that makes the real-time picture worse than it is now. The report says how much of each scene's error is indirect light by comparing the same real-time picture against the reference at a single bounce as well, so a threshold that looks alarming can be read rather than guessed at.

**The dune generator's scenes live in directories of their own too**: [`desert-dunes/`](desert-dunes/README.md), the overlook's terrain drawn by the generator, [`desert-erg/`](desert-erg/README.md), an erg of the owner's reference scale with its own camera path, [`desert-erg-storm/`](desert-erg-storm/README.md), the same erg with the wind's day on and its storms' transport gained, for flying at the game's own rate through a storm, and [`desert-endless/`](desert-endless/README.md), the same erg drawn from the world's tiles round the camera, with no edge; all four are for flying (and walking), not for `reference-compare.ps1`. [`oasis-palms/`](oasis-palms/README.md) is a dozen palms the flora capability's solver makes from their parameters, round a basin on a small dune field, with a camera path that circles them; it needs no sample asset. [`rock-field/`](rock-field/README.md) is the same for the rock solver: three basalt outcrops and a scatter layer of solved boulders and scree on a dune erg, with a camera path that circles the field and walks in between the outcrops. [`ruins-walk/`](ruins-walk/README.md) is one ruined building of the generated kit of boxes over a gentle floor, the scene the walk mode's end-to-end case walks into a wall of; and [`grove/`](grove/README.md) is the same for the trees after the palm: oaks and spruces of the solver's broadleaf and conifer and a palm, on a nearly flat ground; [`leaf-cards/`](leaf-cards/README.md) is four oaks whose leaf cards are cut by a procedural leaf's alpha (alpha-tested geometry, R65), beside the same oaks opaque; [`elder-grove/`](elder-grove/README.md) stands two ancient trees of the megaflora regime 60 m apart among willows, birches and an orchard row — the scene a walk along a major limb runs on and an elven village will be laid into. [`tree-bases/`](tree-bases/README.md) is the tall spruce on four planar ramps of 0, 15, 30 and 45 degrees at eight yaws, the scene a tree's base on sloping ground is held to (G201: no gap under any trunk). [`ruins-walk/`](ruins-walk/README.md) is one ruined building of the generated kit of boxes over a gentle floor, the scene the walk mode's end-to-end case walks into a wall of. [`escarpment/`](escarpment/README.md) is an authored ridge 120 m high whose steep flanks the rocks capability's `cliffs` generator dresses with sandstone faces, a talus skirt and fallen blocks: landscape-scale rock found from the ground's heights; and . [`streamed-forest/`](streamed-forest/README.md) is three thousand of the flora capability's own trees and one ancient on two kilometres of rolling ground, streamed tile by tile through the `authored` placement generator, each ring's trees in their distance form (roadmap W73). [`campfire/`](campfire/README.md) is a fire in a hollow of small dunes at 22:00 under a thin moon, with a ring of stones and two logs, and a prop declaring the same fire for a game to place (roadmap R85). [`lamp-room/`](lamp-room/README.md) is a closed room at midnight lit by two steady lamps of their own colours with emissive globes, and a lantern prop for a game to place (roadmap R86). [`lantern-street/`](lantern-street/README.md) is 64 steady lamps of short reach among 64 walls at midnight, the scene the resolve's cost by the lamps that reach a pixel is flown on (roadmap R87). [`glass-street/`](glass-street/README.md) is a street between two walls of curtain-wall glass with a red box behind the eye and outside its view, the scene a smooth surface's reflection of the scene is held and flown on (roadmap R71). [`glass-reach/`](glass-reach/README.md) is a glass front beside a plaza with towers behind and beside the eye at 20 to 250 m and one hidden behind a block, authored in metres, the scene what a reflection can see when the eye cannot is counted on (roadmap R257). [`glass-room/`](glass-room/README.md) is a lit box room behind a front of a clear pane, an opaque curtain wall and a tinted pane, the scene a thin-walled pane seen through is held and flown on (roadmap R235). [`cave/`](cave/README.md) is one cave passage under a shaft at noon, the bounce's darkest case, with a held view and a walk in from under the shaft for the change between frames (roadmap G213, R171).

**The benchmark scenes live in directories of their own.** [`desert-overlook/`](desert-overlook/README.md) is the first scene of plan 09 §9.4's benchmark corpus: an `engine.scene.Scene`, an `engine.scene.CameraPath` and a README naming the frames where each landmark is hidden, partly hidden and in view. It is a path to be measured along (`engine-view --benchmark`, `tools/flythrough.ps1`), not one frame to compare with a path trace, and `reference-compare.ps1` reads only the `*.json` files at the top of this directory, so it does not see it.

**Today's six.** The pathological scenes §4.8 also asks for — 10⁶ emitters, a mirror room, 10⁵ instances, foliage walls — are open work, and so is a surround (`"views":"surround3"`) case: the reference renders one view.

**One of them compares two different cuts, and the reason is a lesson.** A corpus that only ever renders the real-time path and the reference at the *same* LOD threshold cannot see a LOD defect at all: both sides draw the same wrong triangles. `shredded-atlas` sets `"reference": {"finest": true}`, so the reference traces the source geometry while the real-time path draws a coarse cut of it, and the threshold is over the difference between them. Any scene here can be turned into that kind of gate with one field; this is the first one that is.

Its thresholds are also the first set from **both** ends: 0.0575 / 0.1870 measured, and 0.1231 / 0.6481 for the same scene with the LOD builder's seam rule off, so 0.09 / 0.30 sits between what passes and what the defect produces. That is the discipline the `thin-geometry` row had to learn afterwards ([renderer](../../docs/subsystems/renderer.md#reference-renderer)) — a margin sized only around today's number hides tomorrow's symptom.

| Scene | What it is for | Needs a sample |
|---|---|---|
| `heightfield` | the scene the engine can build with nothing at all, so this one runs on a fresh clone and on a machine with no content | no |
| `shredded-atlas` | the procedural UV-atlas stress fixture ([geometry](../../docs/subsystems/geometry.md#the-shredded-atlas)) drawn at a **coarse** LOD threshold against a reference traced from the **finest** geometry (`"reference":{"finest":true}`). It is the only scene here that compares two different cuts, which is the comparison a LOD defect survives — every other scene compares the same cut to itself, and that is how simplification across atlas islands went unnoticed until 2026-09-19 | no |
| `flighthelmet` | textured dielectrics, metal, normal maps, a self-shadowing shape | yes |
| `helmet-grid` | 3×3 instances: a deep LOD cut, many bottom-level structures, inter-object shadows | yes |
| `thin-geometry` | the Khronos Lantern's thin frame and rope, where triangles fall under a pixel and a rasterized edge and a traced one disagree | yes |
| `wide-frustum` | 1920×360, a 48:9 frustum: the aspect the project owner plays at, in one view | yes |

[Soil feature studies](soil-features/README.md) contain recipes for scarps, gullies, undercuts and fresh/weathered tree throw, cooked with their terrain outside the repository.

[Shrub forms](shrubs/README.md) compare upright stools, low spreading plants, arching canes,
interwoven thickets and sparse dry-site wood, with mixed live/dead stems and fixed-size leaves.
[Wetland studies](wetland/README.md) show sedges, rushes, reeds, tussocks, emergents, floating leaves and irregular patch edges.
[Lawn recipes](lawn/README.md) (G238) are a lawn of one kind and three seed mixes, cooked through the meadow's script.

[Alpine forms](alpine/README.md) compare a moss-campion cushion, basal saxifrage rosettes,
snowbed willow dwarf scrub and sparse plants rooted between rocks, at their botanical scale.

[Rockfall deposits](rockfall-deposits/README.md) show connected talus, mixed fragments and drainage sediment.

[`static-world/`](static-world/README.md) is the one scene here that no generator touches: imported
glTF meshes (a ground mesh, branch-card trees, shrubs, grass, boulders, written by `engine-content
static-kit`, and the Khronos lanterns and helmet) placed by hand, with no terrain, scatter or sky —
what a consumer who uses none of the solvers has, flown at every gate (roadmap T130).

[`scene-facts/`](scene-facts/README.md) is three one-triangle meshes in a world of 32 m tiles, a
plain one, a stochastic one and a specular one, each in a region of its own: the smallest scene
whose facts record says something by region, which `engine-content facts` writes and its test
holds (roadmap R378). It is not for drawing.

[`dense-slope/`](dense-slope/README.md) is one dense fine-leaved sward (the tall sod's crowns at
16,384 leaves a square metre) painted whole over a hillside of up to 31 degrees, a standing pose
held, and three recipes beside it, each a lever on what the primary rays pay: a cook template like
the meadow's (roadmap R397).

[`steep-dip/`](steep-dip/README.md) is a mountain cut by beds dipping 57 degrees (the forest proof
of concept's formation), so its flanks take every attitude of the beds to the slope; the `ledges`
and `cliffs` generators dress it (roadmap G200).

[`torrent/`](torrent/README.md) is a valley falling 42 % with steps and scour pits in its floor
and one spring of 21 l/s: a small flow on a steep bed, where `engine-content flow solve` counts
how whole each line is drawn (roadmap W129, W130).

[`turned-boxes/`](turned-boxes/README.md) is an L-shaped building collided as its two wings and a
block turned 16 degrees off its mesh's axes whose declared box turns with it, by a yaw and by a
rotation: the collision boxes a city's buildings declare (roadmap W220).

[`streamed-bridges/`](streamed-bridges/README.md) is twelve small footbridges in a row, each a mesh
its streamed tile hands over, beside a post of the scene's own mesh: the smallest committed scene
whose tiles hand meshes, with a camera path along the row (roadmap T497).
