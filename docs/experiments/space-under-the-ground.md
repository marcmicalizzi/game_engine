# Space under the ground: where the heightfield is not the ground (W304, 2026-12-08)

**Designed from the code, nothing built and nothing run.** Roadmap W304 asks for a region a scene declares inside which the terrain's heightfield is not the ground: a station five to fourteen metres under a street, a cellar, a tunnel, a mine's gallery, a dry dock. The owner put W302's need beside it on 2026-12-07: a water table is not always level, and the space under it can be dry, by rock, concrete, airflow or pumping. A scene should be able to say so. The gap was found by a city project (it lowers its terrain under every station and link, and those lowered basins are what W302's lake then floods). The design keys on nothing but what a scene declares: nothing in it knows a city, a station or the project.

This page reads what the engine already does under its terrain (its caves), lists every reader of the ground from the code with what each answers in a room under the terrain today and what it would answer inside a declared space, proposes the declaration as schema text, says what the surface over a space and an entrance ask, and stages the work as rows (W323, W324). No schema, source or test was changed, and no number here was measured. The costs are arithmetic, and each says what would measure it.

**Status, 2026-12-22 (W323).** The declaration, the walker and its collision are written from this page (readers 1, 2, 3 and 5; cases 1 to 4 and 8), and what they do is on [the terrain's page](../subsystems/terrain.md#spaces-under-the-ground). What is written there and not here: a point on the footprint's edge is outside, the arithmetic is whole millimetres in i64, a space of any size is taken up to 2,000 km across, and the ground-follow does not step onto a place whose surface is inside a space. The water's depth, the buried count and the wind's boxes are written too (readers 7, 10 and 12; cases 5 to 7). Two things differ from the table: `depth_over`, which came after this page (W307), takes the same rule as `depth_at`; and reader 8 is left as it was, because it answers whether a body is **drawn** at a place, and the picture is not this stage's. The line numbers below are of the tree of 2026-12-08.

## What the caves already do under a terrain

The engine has one capability that puts a walker under its terrain: the cave network ([caves](../subsystems/caves.md)). What it does there, read from its page and code:

- **The walker stands on the cells' meshes.** A cell's collision is `scene_collision`'s proxy of its mesh, as for any mesh ([caves](../subsystems/caves.md#collision-and-clearance)). The heightfield's body stays whole over the cave. The plan keeps `min_cover_m` of rock over every roof, so a capsule inside never reaches the heightfield from below.
- **The surface over it is unchanged.** Nothing over a passage is drawn differently. The cells are closed surfaces wound toward the air, so from inside the walls and roof are the cave's own triangles and never the terrain's underside.
- **An opening is a `TerrainHole`** (W87, [terrain](../subsystems/terrain.md#holes)). It is pasted by hand from the plan's `holes.json`, grown by 0.6 of the apron, because a hole is whole cells. **The cave's own mesh owns the rim**: an apron of rock over the ground 1.75 m out from the opening covers the hole's staircase ([caves](../subsystems/caves.md#mouths)).
- **Water inside is the cave's own field**: the network's water table cuts its void and draws a `water` surface class in the mesh. No scene water body reaches it.
- **What is far is cut by the plan**: a far ring places only the mouth cells ([caves](../subsystems/caves.md#what-a-host-must-know-about-a-portal)).

**What a declared space can take from them as they stand:** the walker on mesh collision under an unbroken heightfield, the hole as the opening, the rule that the entrance's own mesh covers the hole's rim, and later the portal rule for what is resident. **What is the caves' alone:** the field, the plan, the cover check and the mouth found against the ground. A station is authored, not solved, so it has none of these.

**What the caves never had to answer.** No reader of the ground is told that a point is under it. The caves have not met the readers below for four reasons. Their cells are a placement generator's instances, and the off-the-ground count reads authored instances alone. Their collision is a mesh, not boxes. None lies under a scene water body. And the caves' page names no network under a moving ground (the dunes), where `follow` lifts. A city's station meets every one of those readers. The caves' page also asks three things of the terrain's holes that an entrance needs as much: a rim clipped to its outline, an opening the plan cannot say (a hole as a volume, for a portal in a steep face), and a hole a generator can write ([caves](../subsystems/caves.md#what-the-terrains-hole-must-be)). The third is built: R144 (done 2026-11-11) gives a placement generator a hook that returns openings beside its height edits (`GroundPlan::holes`, `domain/scene_gen/include/domain/scene_gen/scene_gen.h:389` to `391`), which the scene reader adds to the terrain's holes. Its done cell leaves the caves' generator calling that hook, and that remains the caves' work. No row carries the first or the second. W324 below takes the first, the rim clipped to its outline.

## Every reader of the ground, from the code

**How this list was made, so it can be made again.** The row names `height_at`, and in the engine that name belongs to the ears' shelter alone. The ground is asked through other names, found from the headers first: `scene_gen::GroundProvider` (`height`, `height_mm`, `surface_mm`, `floor_mm`, `floor`, `grid`, `evaluate`), `scene_gen::Ground` (`surface`, `floor`, `surface_mm`, `floor_mm`), `renderer::TerrainSampler` (`height`, `ground`), `renderer::terrain_height`, `scene_gen::heights_by_place`, `scene_collision::SceneCollision::ground_height`, the walker's `ground_height` and `collision_ground`, and `water::depth_at`. Then, over every `.cpp` outside `tests/` and `bench/` at the base `bf577905c`:

- `(\.|->)(height|height_mm|surface|surface_mm|floor|floor_mm|ground)\(`, read hit by hit, setting aside the hits that are an image's or a view's height;
- `terrain_height\(|heights_by_place|ground_at_world`;
- `depth_at\(`, `ground_height\(`, `collision_ground\(`, and `WindFieldBox` for the wind's boxes.

An earlier form of the first pattern left out `surface` and `floor`. That form could not find `->surface(`, and so missed a game module's water sample (reader 17). The widened form, run again at the base, found 51 files. Beyond those already in the table, it found:
- the game's ground and slope in `apps/engine_view/game_runner.cpp:968` to `995`, which is reader 6's path;
- the roots' placement on the surface in `domain/flora/src/roots.cpp:565`, which is reader 15's kind;
- the live water's bed in `systems/water_live/src/live_water.cpp:632`, which reads the surface to build water on it and is unchanged by a space, like `grid` below;
- the tile set's builders (`domain/tileset/src/masks.cpp`, `cuts.cpp`), the soil's cook, the channels' measures and profiles, and the content build's flow solve (`apps/engine_content/flow_solve.cpp`), which build or measure the surface.

Each hit was read where it decides something about a point. **Not covered by that search:** the callers of `grid` and `evaluate` (the terrain's own meshes and the collision's tiles), and the shaders that read the terrain's heights on the GPU (the layered material, the live water's bed). Those build or draw the surface itself, which a space does not change.

**The answers below assume the case W304 is for:** the terrain **not** lowered. Its surface is the street, a solid room is under it, the room has its own floor, walls and ceiling meshes with collision, and the ground is a still tile set, as a city's is. "Inside" means inside a declared space as proposed [below](#the-declaration).

| # | Reader | Call site (at the base) | In a room under the terrain today | Inside a declared space |
|---|---|---|---|---|
| 1 | The walker's drop and teleport | `apps/engine_view/walk.cpp:1512` (a ray down from the camera), `:1514` (from 20 km up), `:1534` (the provider's height when both miss) | The first ray hits the room's floor, and the walker stands there. With no floor under the camera, the second ray finds the **street**, and the walker is put on it | The same first ray. The second ray and the provider's height are not asked when the camera is inside a space: the drop is refused, naming the place, as W303's "nothing to stand on here" is |
| 2 | The walker carried by the ground (`follow`) | `systems/scene_collision/src/scene_collision.cpp:1598` to `1641`: the lift at `:1631` | On a still ground, nothing (`:1600`, a city's case). On a moving ground (dunes, a time-lapse), the first refresh that moves the tile **lifts the walker onto the surface** over the room, since "a walker is never below the collision ground" | `follow` asks the point form ([below](#column-callers-and-point-callers)), which answers none inside a space (as over a hole). No carry, no lift |
| 3 | The collision's ground under a point | `scene_collision.h:677` (`ground_height`, a column: "its y is not read"). Point callers, which pass the feet: `walk.cpp:1369` (`ground_ready`), `:1631` (the step's held height), `scene_collision.cpp:1608` and `:1619` (`follow`). A column caller, which passes y = 0: `walk.cpp:1227` (`collision_ground`, which the ears' shelter asks, reader 14) | The street's height under the room. `ground_ready` is true, and the step's error statistic compares the street with the drawn street (harmless) | The point callers move to a point form that answers none inside a space, and `ground_ready` then asks `covers` (a held tile), as W303's walker does with no terrain, so readiness does not wait for a ground that is not there. The column form and its column caller are unchanged ([below](#column-callers-and-point-callers)) |
| 4 | The terrain's own collision body | `scene_collision.cpp:910` (`make_ground_body`), holes at `:895` | Whole over the room. A capsule inside a room with a ceiling never touches it. **On a stair up through the surface with no hole, the heightfield's underside is a ceiling.** The engine sets no back-face mode on the character (`domain/physics/src/character.cpp:223` to `247`, read). Jolt is fetched at the tag `v5.6.0` (`cmake/EnginePhysics.cmake:14`). At that tag, `CharacterVirtual.h` defaults `mBackFaceMode` to `EBackFaceMode::CollideWithBackFaces` (read, MIT). `CharacterVirtual.cpp` hands it on to the `CollideShapeSettings` of its collision check and to the triangles' mode of its shape casts (read). Not read: whether the height field's own collide functions honour that mode | Unchanged. An opening is a hole (W87 today, W324's cut later). A space never removes collision: a space under an unbroken heightfield is walked exactly as a cave is |
| 5 | The ground-follow walker (no physics) | `walk.cpp:1565` (drop), `:1652` to `:1667` (each step) | The feet are put on the **street** at every step | Refused inside a space, with W303's sentence for a scene with nothing to follow. A walker without physics cannot know a floor |
| 6 | A game's ground height and slope | `walk.cpp:1338` (`Walker::ground_height`: `ground_at`, a column), handed to a game module by `apps/engine_view/game_runner.cpp:968` to `995` | The street's height | Unchanged: a column question whose answer is the surface. A game asks a cast for a floor, as apps.md says for W303 |
| 7 | Wading: the water's depth at the feet | `walk.cpp:573` → `apps/engine_view/main.cpp:1534` → `systems/water/src/water.cpp:336` (`depth_at`; `:345` reads `ground.surface(at)`, which reads x and z only, `scene_gen.h:106`) | `at.y` is never read. Under a closed body's outline (a pond, a harbour), the walker **wades in the body's depth over the room's ceiling**, metres under its feet. Under an open body, the street over the level gives none. Over a lowered terrain, W302 | Inside a space, only the bodies the space names count. A space names none and is dry. This is the one change to `depth_at`: its point's `y` is read, for the space test alone. W307 (the depth to what the feet stand on) stays its own row and agrees: in a named body, the depth is over the floor |
| 8 | Whether a body's water is at a place past its outline and rim | `systems/water/src/outline_index.cpp:123` (an open body only: `depth_at` asked at the body's level) | The open body's answer over the street: none where the street is over the level | The same call at the level. A space whose roof is over the level and that names no body (a dry dock open to the sky) answers dry there, which is the dock's case |
| 9 | The open plane's flood (the picture) | `domain/gfx/shaders/visibility_resolve.slang:1566` (`open_water_pixel`), [water](../subsystems/water.md#to-the-horizon) | An eye at or under the level sees no plane. From above, the plane is drawn over any surface under the level along a pixel's ray: in a stairwell under the level, it is drawn | Not stage 1's. A space's footprint is dry in W302's mask, which both the resolve's plane and `depth_at` are to read. Until then, a stairwell under an open body's level shows the plane, as it does today |
| 10 | Instances off the ground (T74, T246) | `systems/renderer/src/scene.cpp:3343` (`heights_by_place`), `:3374` to `:3383` | Every authored instance of the room with `ground: false` is compared with the street and **counted buried** | An instance whose translation lies inside a space is compared with nothing and counted as under a space, a count of its own in the summary, so a reader of the load sees it. T246 (a mesh as the ground) stays its own row |
| 11 | `ground: true` fires, lamps, instances, scatters | `scene.cpp:3312`, `:3315`, `:3369`, `:3501` | Stood on the street | Unchanged: a column question. An object in a room is placed at an absolute `y` |
| 12 | The wind field's boxes | `systems/renderer/src/wind_places.cpp:327` (`scene_wind_boxes`), `:292` (a box's base and top), `:299` (stacked boxes), `:480` to `:488` (a tile's ground is the lowest base in it) | Each box collider of the room is **a building to the wind**, and its base **lowers the tile's ground** to the room's floor, so the field's slices start metres under the street | A box wholly inside a space (its top at or under the roof, its centre in the footprint) leaves the field and the tile's ground. A box that reaches above the roof (an entrance's canopy) stays |
| 13 | The medium's dust at the eye | `systems/volumetrics/src/volumetrics.cpp:1055` to `:1071` (the eye's height over the 32 m lattice of the ground) | The eye's height over the ground is negative, and `dust_extinction` clamps it to 0 (`volumetrics.cpp:172`): the densest dust there is, the ground layer's, is at the eye in the room | An eye inside a space has no outdoor dust at the eye (none, or the space's own when a medium is declared for rooms, which nothing does yet) |
| 14 | The ears' shelter (S114) | `apps/engine_view/game_sound.cpp:343` to `:363`, with `:371` (`collision_ground`); asked by `systems/world_sound/src/world_field.cpp:793` | The casts go down from over the feet, meet the room's ceiling or the ground, and shelter nothing: the free wind is heard in the room | Inside a space the listener is wholly sheltered (the lee's share at its least). A stage of its own, small |
| 15 | Placement generators on the surface | `context.ground.surface_mm` in the sward (`domain/flora/src/sward_placement.cpp`), the roots (`domain/flora/src/roots.cpp:565`), litter, wetland, village, rocks, routes, channels, caves, walls; `systems/scatter/src/placer.cpp:612`; the water's placement exclusion `domain/scene_gen/src/exclusion.cpp:403` | Placed on the street, which is right | Unchanged: they place on the surface over the roof. An opening is a hole, which the exclusion already reads |
| 16 | A camera path's grounded key, the protocol's ground sample | `systems/renderer/src/camera_path.cpp:72`, `systems/renderer/src/ground_sample.cpp:110` | The street | Unchanged (column questions). The ground sample may report the spaces over its column later |
| 17 | A game module's water sample | `apps/engine_view/main.cpp:1542` (`query.sample(WorldPos{x, 0.0, z}, ...)`, behind the hot-load interface's water sample, which carries x and z only), `systems/water/src/query.cpp:192` to `232` (`WaterQuery::sample`: the bodies through `body_water_at`, whose `:60` reads `ground->surface(at)` past a body's depth map, and the channels) | In a room under a pond, the **pond's depth**: the cooked map's, or the level less the street. The point's height is not known to the call | **Not stage 1's to change**, and stage 1 must say so in its page. The interface carries no height, so the sample cannot tell a room from the street over it. Stage 1's choice: it stays a column question ("the water over this place"), which its answer is right for, and the page says a game's character in a room must not read it as the depth at its feet. Giving it a height would move the hot-load interface's version and every game module's build, which is a row of its own if a game needs a point's water. That is recommended over widening the interface in stage 1 |

**What the table says plainly.** On a still ground, a walker dropped from a camera inside a room, over the room's floor, already stands and walks there with the terrain not lowered. Readers 1, 3, 4 and 6 do nothing wrong in the room itself. What a lowered terrain was avoiding is, by the code, at the edges: the entrance (reader 4, a stair into the heightfield's underside), a drop with nothing under it (1), a moving ground's lift (2), the water under a closed body (7), the counts and the wind (10, 12), the dust and the ears (13, 14). The project's own reason is in its text, not here, so this is what the code says, not what the project found.

### Column callers and point callers

Some readers ask about a column and pass no meaningful height. The ears' shelter asks `collision_ground` at a place up the wind, and that call makes a position with y = 0 (`walk.cpp:1227`). If `ground_height` began reading `y`, such a caller would be told "no ground" over a space's whole footprint whenever the space spans 0 m. That is a fault keyed on sea level, and it would show only in a scene whose rooms happen to straddle it. **The choice: two forms, not one form whose callers pass a height.**

- **The column form** is `ground_height` as it is, and it never reads `y` or a space.
- **A point form** beside it reads `y` and answers none inside a space. Its name is the implementer's; `ground_under` is used here.

The reason is that a column caller has no height to give. A probe up the wind is a place, not a point, and a game's question names x and z. Asking each such caller for a height invites the y = 0 fault at every new call site, while a separate name makes the choice visible where the call is written.

- **Point callers** (they hold the feet, and move to the point form): `walk.cpp:1369` (`ground_ready`), `walk.cpp:1631` (the step's held height), and `scene_collision.cpp:1608` and `:1619` (`follow`).
- **Column callers** (they stay on the column form): `walk.cpp:1227` (`collision_ground`, and through it the ears' shelter at `game_sound.cpp:371`), and the collision's bench.
- **The same split for the water.** `depth_at`'s walker caller (`main.cpp:1534`) passes the feet and is a point caller. `outline_index.cpp:123` passes the body's level, a point that a space's test is right for (reader 8). The game's water sample is a column caller (reader 17).

## The declaration

Proposed as schema text, nothing edited. It goes on the terrain entry beside `holes`, because a space, like a hole, is part of the terrain entry that every provider reads (the dunes, the waves, an authored tile set), and a scene with no terrain needs none (W303 walks it):

```
/// A space under the ground (W304): a prism a scene declares, inside which the terrain's heightfield
/// is not the ground: a station, a cellar, a tunnel's bore, a mine's gallery, a dry dock. It holds
/// every point strictly inside `polygon` in plan (x and z of world positions; simple, either
/// winding; y is not read) with `floor_m <= y <= roof_m`. It draws and cuts nothing: the surface
/// over it is the terrain's as before, and an opening through the surface is a `TerrainHole`. A
/// point inside it is dry unless `water` names the scene's water bodies that lie in it; a name the
/// scene does not have is refused with a sentence naming the space. Several spaces may overlap.
struct TerrainSpace @version(1) {
  name: string
  polygon: worldpos[]
  /// The lowest point a reader may ask about inside it, world metres: under the walking surface by
  /// at least the collision's padding (a tenth of a metre is enough).
  floor_m: f64 @unit(m)
  /// The highest. At or under the ground's surface where the space is closed; over it where the
  /// space is open (a stairwell, a dry dock), so the air in the opening is the space's.
  roof_m: f64 @unit(m)
  water: string[]
}

/// ... version 12 `spaces` (W304).
struct Terrain @version(12) {
  ...
  /// Spaces under the ground (`TerrainSpace`; W304). Empty, the default: every reader answers as
  /// before, and no cache key moves.
  spaces: TerrainSpace[] @since(12)
}
```

**Why a prism.** The readers ask two kinds of question. A column question asks whether a space lies under this place in plan: W302's mask, and a tile's ground for the wind. A point question asks whether this point is inside: the walker, `depth_at`, the count. A footprint with a floor and a roof answers both, so one shape serves every reader, and "one of each" is not needed. The footprint is a polygon and not a box so that an L-shaped concourse or a curved link is one entry. A box is a four-point polygon. A station of several levels, or a platform under a mezzanine, is several prisms. The heights are absolute world metres and not depths under the surface, because a room's floor is a built level that does not move when the ground over it is edited (T74's floating trees are the lesson the other way round).

**The alternatives weighed.**

- **A set of oriented boxes.** It is cheaper to test, but a curved tunnel needs many, and a polygon covers the box.
- **A closed mesh as the volume,** inside by ray parity. It is exact for any shape, but the test costs a ray a point, and a mesh is the wrong owner for a declaration a reader must answer on the tick.
- **Inferred from the collision** ("a point with collision over it under the surface is indoors"). Nothing to author, but it is a guess. It cannot tell a dry dock from a quarry or a pond from a sump, and the owner asked for a declaration.
- **A field of the `Scene` root.** It would let a scene without a terrain declare one, which nothing needs, and the root's fields are a pinned hub.

**Recommended:** the prism on `Terrain`, as written. **Judgement calls left to the owner:**

1. The name. `spaces` is used here; `under` and `voids` are the others.
2. Whether a body inside is named by the space (`water`, as above) or by the body (a `WaterBody` field naming its space). The space is recommended: the row says "dry unless a body is declared in it", and the dry dock is the space's fact, not the lake's.
3. Whether `roof_m` may be left out to mean "up to the surface". This is not recommended, because the test would then cost a ground query.

**Which versions move.** `engine.scene.Terrain` 11 to 12 with `spaces`, and a new `engine.scene.TerrainSpace` at 1. `Scene` (16) gains no field. The terrain's derived keys do not move: `terrain_hash` and `terrain_tile_key` hash named fields by hand (`systems/renderer/src/terrain.cpp:509` to `585`, the holes added only when present), so a new field enters no key unless it is added there, and it must not be. A space changes no height and no triangle.

**What a test costs, and the structure that keeps it cheap.** Built once when the scene is read, beside the holes (`scene_gen::TerrainSpaces` in `domain/scene_gen`, as `TerrainHoles` is):

- **Empty, the common case:** one `empty()` branch a reader. The forest and every scene that declares none pay that, and nothing reads the index.
- **The index:** each space's footprint bounds binned on the world's 64 m cells (`WorldCell`), one hash map from cell to a run of space indices in one array. A point test floors x and z to the cell, makes one lookup, and then for each candidate checks the y range (two compares), the bounds (four), and the polygon by even-odd over its edges, in whole millimetres as the holes' tests are, so a point is inside on every toolchain or on none.
- **A station's count:** tens of prisms, one to four candidates a bin. The project's lowered area is about 39,700 m² under its built tiles, so between 16 and 160 prisms at 2,500 to 250 m² each, which is arithmetic and not a count.
- **A city's count:** with a cellar under every building, 10⁴ to 10⁵ prisms of four to eight points. That is under 2 MB at 10⁴ (points 16 bytes each, bounds and heights 48, a bin entry 4 and a map slot about 16), scaling linearly, and still one lookup and a handful of polygons a point.
- **The callers' rates:** the walker makes two to four tests a tick (the step's held height, the follow, the wading and its chest probe). The load makes one an authored instance (the count) and one a box (the wind): 10⁵ to 10⁶ tests on a large city, tens of milliseconds at a few tens of nanoseconds each. These are estimates. **What would measure them:** a bench row `scene_gen.terrain_spaces` (points against 10², 10⁴ and 10⁵ prisms, the caves' bench as the model) and the walk's own timing fields.
- **On the frame's path** the index is fixed once the load has built it. A test reads it and allocates nothing, so the walker's tick and the frame loop stay free of allocations.
- `TerrainHoles` scans its holes linearly. That is right for a few mouths, so the bins are the spaces' own and are not shared.

## The surface over a space, and the cut at an entrance

**Over the roof nothing changes, and "nothing" asks only that the space enter no key.** A space moves no height and leaves out no triangle. Every consumer of the surface reads the same triangles, so each keeps its bytes by construction, and none needs a case of its own beyond one that pins the keys:

- the world tiles' meshes and their cluster DAGs (`terrain_tile_key`), the far levels and the grid (`terrain_hash`);
- the pool's terrain stage, the three rasterizers and the ray path;
- the per-frame bottom- and top-level structures and the cascades.

That case is W323's "a declared space keys and draws as before". What a room needs from itself:

- **Its own ceiling.** Seen from under it, the terrain's clusters face away, the cone test drops them from the picture (AGENTS.md, "Normal cones"), and the sky would show through.
- **Its own light.** Traced shadows and the cascades shade a room under the terrain as a closed space, as the caves' page says of its cells.

**At an entrance, stage 1 is the hole there is.** The author declares a `TerrainHole` over the stairwell (W87), and extends the space's footprint and roof over the stairwell up to and over the surface, so the opening's air is the space's (dry, no outdoor dust, no wind box). What it looks like, from terrain.md's rule:

- The opening is the cells wholly inside the polygon, so its edge is a staircase up to a cell's diagonal inside it: 0.71 m on the 0.5 m level, 1.41 m on the 1 m level.
- A level whose cells are larger than the opening closes it. A 4 × 10 m stairwell is open on the 0.5 m and 1 m levels and closed on a 4 m far level, which is drawn where the stairwell is a few pixels. On the 2 m level it is open only when its long edges fall off the 2 m lattice's lines. With both edges on lattice lines, the two cells across the stairwell each have corners on an edge, so neither has all four corners strictly inside, and that level closes it.
- The collision falls through the same cells, and every rasterizer, the ray path and the cascades agree.
- **The entrance's own mesh covers the rim**, as a cave's apron does: a kerb, a canopy, the stair's walls standing a few centimetres over the ground round the opening. A ring's chunk of the dunes draws no hole, but a city's ground is a tile set, so that limit does not reach it.

**The cut as a second stage (W324)** is the caves' first ask of the hole, which no row holds: the triangles of a rim cell clipped along the outline, so the opening is the polygon and the lip can shrink.
- The cut cell's triangles enter its tile's DAG with the outline's vertices locked, as a hole's rim corners are now.
- Its tile's key adds the clipped cells' hash, as `window_hash` does for hole cells.
- The far levels close it as today, and the structures read the new triangles like any other.

Writing an opening without a paste is not W324's. A generator returns its holes through R144's hook, and an author writes a `TerrainHole` beside the space.

A portal in a steep face (a tunnel's mouth in a hillside) is the caves' second ask, a hole as a volume, and is not W324's: it is proposed unnumbered below.

## The stages

**Stage 1, W323 (M): the declaration and the readers honour it; the picture unchanged.**

- `TerrainSpace` and `Terrain` 12 in the schema; `scene_gen::TerrainSpaces` (read, refused with sentences for a polygon of fewer than three points or one that is not simple, `floor_m >= roof_m`, a body named that the scene has not, and a named body whose outline does not reach the space's footprint), with its bins.
- Readers 1, 2, 3 and 5 in the walker and the collision, the point callers moving to a point form and the column form left as it is ([column callers and point callers](#column-callers-and-point-callers)).
- Reader 17 stays a column question, and the stage's page says so.
- Reader 7 in `water::depth_at` (reads `at.y`, and only the bodies a space names count inside it).
- Readers 10 and 12 at the load.
- It depends on nothing open, and it can be built beside W302 and W307, whose cases it must not move.
- It spans five modules (`scene_gen`, `scene_collision`, the walker in `engine_view`, `water` and `renderer`). It could be two rows: the walker and its collision (readers 1 to 5), and the water and the load's counts (readers 7, 10 and 12). The split is the owner's.

The cases, by name, each asserting with room:
  1. `scene_gen: a point inside a declared space is under it, and on its edges and outside it is not`: corners and edges of a concave footprint at whole millimetres, y at the floor, the roof and a millimetre past each; an empty set answers with no lookup (a count of bins asked, zero).
  2. `scene_collision: no ground under a point in a declared space, and a walker there is not lifted`: on a moving ground risen a metre past the feet, inside a space the lifts are 0 and the feet's y is unchanged to the bit; outside it the walker is lifted as `follow`'s cases have it. The column form, asked through the walker's `collision_ground` (y = 0) over a space whose floor and roof span 0 m, still answers the heightfield's height, so a column caller is never told "no ground" by a space. This case fails without the stage, since the lift happens.
  3. A guard, not a mend's case: `walk: a walker stands in a declared room under a still terrain and walks it to the same end twice`. It holds at the base too, because on a still ground the room already works. It must keep holding once the stage moves the walker's callers to the point form, and the still ground is the city's case. The lift on a moving ground is case 2's, which fails without the stage; putting the walk itself on the dunes would test the same lift at a walk's cost. The case: a box floor 10 m under a terrain's surface, a 3 m room with its ceiling; a drop inside, a walk across, the feet within the step height (0.35 m) of the floor at every tick and never over the ceiling, the same hashes twice; a terrain walk that declares no space hashes as before (its existing pins unmoved).
  4. `walk: a drop in a declared space with nothing under it is refused, naming the place`: the camera inside a space over no floor stays flying and the refusal is counted; the same drop outside every space stands on the surface as today.
  5. `water: a declared space under a body is dry unless it names the body`: a pond over a room reads 0 in the room and its depth on the street; the same room naming a sump inside it reads the sump's depth over its floor; an open body's level over a dry dock open to the sky reads 0 inside the dock and its depth past the dock's footprint.
  6. `renderer: an instance in a declared space is not counted buried`: one instance 10 m under the surface counts one buried without the space and none with it, and one under a space.
  7. `renderer: a wind box inside a declared space is not a building to the wind`: the boxes' count and the tile's ground with and without the space; a box reaching over the roof is kept.
  8. `renderer: a declared space keys and draws as before`: `terrain_hash` and every tile's key are equal with and without spaces, and the forest's and the desert's scenes (which declare none) read as before.

**Stage 2, W324 (M): a hole's rim clipped to its outline.**

- A rim cell's triangles are clipped along a hole's outline in the world tiles' meshes, with the outline locked through the DAG, so an entrance's or a mouth's opening is its polygon.
- Cases: a rim clipped to within a millimetre of its outline at every level that draws it, a terrain with no openings byte-identical, the collision's opening inside the drawn one.
- It reads nothing of a space, so it needs no other row: it can be built now, beside W323 and W302 (the water's mask). It also serves the caves' mouths.
- What it leaves: the placements kept off an opening's lip. The exclusion reads a hole, but not the lip round it, which the caves' page asks for ([caves](../subsystems/caves.md#what-the-terrains-hole-must-be)), and no row carries that today.

**After them, unnumbered, in order:**

- **The water's picture at an opening (S, with W302; roadmap W326 carries it).** A space's footprint is dry in W302's mask, which the resolve's open plane reads, so a stairwell under an open body's level shows no plane. It needs W302's stage, and the resolve's files.
- **The ears and the dust in a space (S).** Readers 13 and 14, from W323's index. Beside anything.
- **An opening in a steep face (M):** a hole into a space or a cave's mouth through a face the plan cannot say, the caves' hole as a volume (the ground's triangles inside it dropped whatever their slope). It needs W324.
- **Rooms resident by portal (L):** the caves' portal rule for authored spaces, so a city's underground is loaded by what can be seen. It needs the streaming path's contract, which the caves wait for too.

**What W323 does at an entrance meanwhile, and what it looks like:** the hole as today, a staircase rim covered by the entrance's own mesh, open on the near levels and closed far off. It is the cave mouth's picture.

## Grounding: how deep such rooms lie and what keeps them dry

The real things are spaces kept dry under the ground or under a water table. This is the design's sanity check, not its body. Each source is marked by how it was read. All are web pages read through the fetch tool. No PDF was opened, and no number from code or data is used.

- **World Construction Network, "NATM in Toronto" (2020-05-21), read.** In Toronto, "stations have typically been constructed at a relatively shallow depth of less than 20m beneath the ground surface". The newer lines go to 40 m. The stations of the line it describes "are constructed below the standing ground water level", and were kept dry during excavation by round-the-clock dewatering. Terms: the publisher's; one sentence quoted.
- **WSP, "Cut-and-cover tunneling" (a firm's service page, undated), read.** Cut and cover is "usually reserved for relatively shallow tunnels", common to about 20 m and rarely past 30 m. Groundwater is held by dewatering, a watertight support of the excavation, permeation, jet grouting or ground freezing. Its East Side Access example limited the drawdown to under 0.6 m. Terms: the publisher's.
- **The deep stations.** Arsenalna in Kyiv is at 105 m: Dixon 2021, "Kiev Metro", Subterranea Britannica, read 2026-12-23 (105.5 m there; no notice on the page). Badaling Great Wall's tracks lie about 102 m down: Guo Kai, *China Daily*, 2017-07-31, read the same day (© China Daily; written before the station opened). Hongyancun in Chongqing at 116 m is a general encyclopaedia's (Wikipedia, "Deep level underground"): no primary was opened, one page tried did not give the depth and another host refused, so it pins nothing. The same article draws the line between shallow and deep at 20 m, deep meaning built by a method other than cut and cover, and names no source for it; WSP's 20 m above is the figure to use. It puts London's sub-surface lines close under the street, with no depth.

**What they bear out.** The row's five to fourteen metres lie inside the published shallow range (under 20 m, cut and cover), which is consistent with them but does not confirm them: no source read gives a station's depth figure by figure. Deeper rooms exist: 30 to 40 m on newer lines, over 100 m at the deepest stations, and deeper still in mines. So the declaration sets no limit on depth, and `floor_m` is any height. **What keeps them dry** is engineering at the space's boundary: walls cut off from the water, membranes, grouting, pumping. It is never the water table's shape. That is why the design makes dryness a property the space declares, and not something a reader infers from a level, which is the owner's point about W302.

## Not settled here

- **Whether Jolt's height field honours the back-face mode in its own collide functions.** The rest was read: the engine sets no mode (`character.cpp:223` to `247`), the character at the fetched tag `v5.6.0` defaults to colliding with back faces, and it passes that mode to its collision check and its shape casts. So, unless the height field ignores it, the heightfield's underside is a ceiling to the walker. A stair through an unholed surface is the case that would show it.
- **Which readers the project's lowered terrain was actually avoiding.** Its text does not say, and its folder was not opened. The table says what the code does.
- **The lowered area's prism count.** It is estimated from an area, not counted.
- **Whether a game's ground height (reader 6) should report the spaces over a column.** It is left as the surface, as W303 left it.
