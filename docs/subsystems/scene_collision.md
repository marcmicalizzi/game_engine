# scene_collision (systems, capability)

**Purpose.** Static collision bodies from the scene, kept round a walker: the **ground** as a heightfield a tile, sampled from the scene's ground provider (`scene_gen::GroundProvider`: the renderer's waves, the terrain capability's dunes) at a collision spacing, and the **placements** — what the scene's placement generators put on the tile, the ruins' walls, corners and rubble — as one static compound a tile of each piece's proxy, in a `physics::World`, for a `physics::CharacterBody` ([physics](physics.md#the-character)) to walk on. It is a world consumer ([world](world.md#the-consumers)): the bodies of a tile exist while the walker's tile ring holds the tile, and are made and let go as the ring moves, within the ring's budget. It builds nothing the renderer draws and links no generator — each is found in the scene-generator registry by the name the scene gives ([scene_gen](scene_gen.md)); what it holds can be drawn over the picture for a look ([Seeing the collision](#seeing-the-collision)). Its first host is engine-view's walk mode ([apps](apps.md#walking)); a game's player, and later an NPC at LOD0/1, walk on the same bodies.

## Why this shape

- **A consumer of its own ring, stepped at the walker's ticks.** A character's contacts are sorted by body id ([physics](physics.md#the-character)), and body ids come out of the physics world's free list in creation order, so *when* a body is made decides which id it gets and so, bit for bit, where a walker that touches it ends up. A consumer registered in a host's drawing ring — engine-view's `--world` ring, updated once a frame from the camera — would make bodies at frame boundaries, which a live window and its offscreen replay place at different ticks. So the walker's host keeps a ring of its own, one ring of `walk.collision.radius_tiles` round the walker's feet, and updates it once a tick, before the step (`view::Walker`); the same session and its replay make and let go of the same bodies at the same ticks, and a recorded walk replays bit for bit. The ring is the world capability's own (`world::World`), with its hysteresis, its budget and its tile order: the rule for which tiles are held is the one every other consumer is held to, not a second one.
- **Registered after the ground and the placements.** In a world that also holds the scene's ground and placements consumers ([world](world.md#the-consumers), "The order"), this row goes after them: a tile's collision is made from what is on the tile, after it is there, and let go before it goes. engine-view's walker keeps a ring of its own (above), where it is the only row.
- **Where the placements come from.** A **streamed** scene (`renderer::SceneData::streamed`, `--world` or a scene's `world` block) keeps its placement entries for the world, and this consumer opens each entry's generator again and asks it for the tile (`scene_gen::PlacementGeneratorDesc::tile`) in the representation the scene's **inner ring** draws — what is drawn round the walker: the ruins' blocks where the scene lays blocks near, their sections otherwise. A scene **read whole** has its placements among its instances already, so a tile's placements are the instances whose bounds reach into it — the generator's `tile` is the whole read restricted to the tile, so this is the same set, and it also gives the scene's own meshes a body (an instance counted by every tile it reaches, so a wall across a tile edge is whole from either side). The terrain's instance is the ground's, and a skinned instance moves, so neither gets one.
- **One compound a tile, one proxy a mesh.** A ruin laid in blocks is several hundred pieces; a body each would put hundreds of bodies a tile in the broadphase. A static compound (`physics::World::create_compound`) is one body a tile with its own tree over its pieces, and its pieces are shared shapes: **one proxy per mesh and scale**, however many instances.
- **The proxy is the mesh's own LOD DAG cut at 5 cm, never the full-detail mesh.** The choices the brief named were the member's own coarse level, its convex hull, or its boxes. A hull or boxes fill a doorway and a window — a walker could not pass through the ruins' own openings, and a fallen wall's broken top would be a sheer box — so the proxy is the member's **coarse level**: the cut of its cluster DAG where each cluster's own error is within `walk.collision.mesh_error_m` (5 cm) and its parent's is not — `geometry::lod_selects`' rule with the threshold in metres instead of pixels — the coarsest surface that stays that close to the full one, welded by source vertex so the backend sees shared edges (and finds its internal ones), as a static triangle mesh. For a member of the kit of boxes, or a block of the synthetic block kit, that is the mesh itself (a box's 12 triangles, a low block's 44); for a 3 m test ball of 8,192 triangles it is 510, whose surface stands at most 4.2 cm off the leaves' (the test below); a scanned member of thousands of clusters is cut to its coarse clusters and never collides as its leaves. The error is in the mesh's own units divided by the instance's largest scale, so a scaled instance gets its own proxy at the right error.
- **The broadphase is rebuilt once an update that changed bodies** (`commit`, and after a refresh that rebuilt a tile). The backend's broadphase trees give back the nodes of the bodies taken out of them only when a tree is rebuilt, which `physics::World::step` does and a world like this one — static bodies and a character, never stepped — never would. So a walker's world ran its trees out of nodes after a few thousand tile changes: the ring-change bench (`scene_collision.ring_change`, three tiles in and three out an update) found it within seconds as Jolt's `QuadTree: Out of nodes!` and an assert, which in a Debug build on Windows is a modal abort box on the owner's screen that holds the process until somebody clicks it (2026-09-28). A rebuild of a handful of bodies — two a tile, nine tiles — costs microseconds. The long-walk test runs seven thousand bodies through a world of 256 with it, but did not fail without it (single bodies added into a root with a free slot allocate no node); the bench, whose updates add six bodies at once, is the case that does, which is a reason it is run.
- **The ground is a heightfield on the world's lattice.** A tile's heightfield covers the lattice points from the one at or west of its west edge to the one at or east of its east edge — 34 × 34 at the default 1 m on 32 m tiles, because the backend stores heights in 2 × 2 blocks and wants an even count — on the world's grid at the spacing (`scene_gen::ring_lattice`), so two neighbouring tiles share their edge samples bit for bit and the seam is closed. The heights are the provider's `grid` at its own time: exactly its `height` at those points. The backend quantizes them to 8 bits within each 2 × 2 block's range, half a millimetre at most measured on the test's saddle.

## The ground moves

**Still authored terrain uses the same native source by default** (2026-10-23, W67). `GroundProvider::tiles()` preserves the set's filter and data refusals through the registry, so a collision consumer needs no typed tileset accessor. The authored bowl/walk test now exercises this default path; lattice heights remain the source's to the bit, and missing tile requests fail instead of creating zero-height bodies. Its source has no time and remains static alongside the streamed renderer layout.

Under a time-lapse ([renderer](renderer.md#the-dunes-in-time-lapse)) the drawn sand is not the ground's function at one time: each terrain level draws **two fields and a blend**, `a (1 − t) + b t`, the pair timed by how far the fastest band travels and crossed within a per-frame bound. The collision follows **the drawn pair, not the true surface**, so the walker stands on the sand the player sees, cross-fade and all: the host hands the consumer the finest level's pair and blend once a frame (`GroundTime`, from `renderer::TerrainMotion::level_stats`), and every tile keeps the two fields on its own lattice and the heights its body was built with.

**What is walked on is what is drawn** (2026-09-30, [ADR-0050](../adr/0050-the-ground-is-drawn-from-the-worlds-tiles.md), proposed). The ground's heights come from a **tile source** (`scene_gen::TileSource`, [scene_gen](scene_gen.md#the-tile-source)): the ground provider seen as tiles (`GroundProvider::tiles()`, its own heights to the bit) unless `create` is handed another — the one the renderer draws the world's tiles from, where it does ([renderer](renderer.md#the-ground-from-the-worlds-tiles)). Then the heightfields are that source's heights on the collision's lattice, still or at the drawn pair's two times, and the pair handed over is the finest *tile* level's, so a tile some other source made — one built ahead of time and read back from disk — is the ground the walker stands on as well as the one drawn. The provider still stands the placements: a generator is handed its floor. engine-view hands its walker the renderer's source (`Walker::start`), and a walk over the erg drawn from the tiles is the same walk, to the walker's state chain, as over the grid, with the feet within 10 cm of the finest tile level as drawn (`apps/engine_view/tests/walk_view_tests.cpp`).

**The rule** (`refresh`, once a tick): a tile whose drawn pair changed has the new field evaluated — when the level handed over, its old b is its new a, the same heights to the bit, and only the new b is evaluated; and a tile whose body's heights stand off the drawn heights at any of its samples — the pair blended exactly as the renderer blends it — has its body rebuilt at the drawn blend: **the tiles under the walker** (the one holding its feet and any its capsule's radius reaches, which `refresh`'s `reach` names) once they stand more than **`k_underfoot_error_m` (1 mm)** off, at every update and outside the budget; **every other tile** once it stands more than **`walk.collision.ground_error_m` (5 cm)** off, at most `walk.collision.max_refreshes` (2) of them a tick, nearest the walker first. Both surfaces are the same piecewise-linear interpolation between samples on a lattice, so the largest difference is at a sample and the rule bounds it everywhere on the collision's lattice.

**Why a millimetre under the walker** (2026-09-29, [the experiment](../experiments/walk-in-time-lapse-2026-09-29.md)). Until then the tile under the walker kept to the 5 cm too, and the camera is the walker's eye: standing on the erg with the dunes at 600 game seconds a real second, the owner saw the ground "change smoothly for about a second, then jump in height", over and over. His frame records say the drawn sand never jumped — its largest move 0.2–1.3 mm a frame, no frame more than 1.8 times its neighbours' — and his eye stood still while the sand sank away under it, then dropped 4.65 cm in one frame when the tile was rebuilt, 45 times in 65 s, every 0.6–3.6 s. What stopped it after about 20,000 ticks was the wind, not the rule: the record's next two game days are calm, the renderer's next pair spanned 2.2 of them, the sand slowed about thirty-fold and a 5 cm step would have taken minutes. A millimetre is under a pixel at the feet on his 11520 × 2160 and does not step; the price is rebuilds of the walker's tile — 189 against 21 standing 20 s at 600 on the erg in the model — and it is a constant rather than a tunable because a smaller one buys nothing the eye can see and rebuilds the tile every frame.

## The walker goes with the ground

`follow(walker)`, which the walker's host calls in place of `refresh` once a tick, before the character's step: the refresh round the walker's feet, within its capsule's radius, and then the walker moved with what that did under it.

- **Standing on the ground, it is carried.** When the character stands (`physics::Ground::OnGround`) on a held tile's heightfield — the ray straight down from just above its feet, past the round bottom's rise on the steepest ground it stands on, meets a tile's ground body and not a placement — it is moved straight up or down by the change of the collision ground under its feet: it keeps the offset it stood at (a slope's rise under the capsule's round bottom, the backend's padding), so it neither hovers nor sinks, and its eye rises and falls with the drawn sand a frame at a time.
- **A walker is never below the collision ground after a refresh.** Wherever it is — in the air, on a placement the sand has buried, carried or not — feet the ground has risen past are lifted onto it, at the collision ground's height there, which is the ground provider's drawn pair blended on the collision's lattice. Inside a space the scene declares, the ground overhead is not the walker's, and it does neither ([Spaces under the ground](#spaces-under-the-ground)).
- **Its velocity.** Both go through `physics::CharacterBody::teleport`, which leaves it standing where it is put with no velocity: the vertical speed of a fall or a jump the sand caught is dropped, as a landing drops it, and the horizontal speed is the input's, which every step sets anew — so a walker walking or sprinting up a rising dune keeps walking. Being carried is not climbing: engine-view's summary counts `climb_m` from where the sand left the walker.
- **On still ground `follow` is `refresh` and nothing else**: no carry, no lift, no teleport in the character's hash chain, so a recorded walk there replays bit for bit as before.

**Why the collision has to move the walker.** The backend's virtual character moves only by its own sweep ([physics](physics.md#the-character)), and a rebuilt heightfield is a new static body under it that nothing moves it with. Sand that dropped away left it standing on its old contact until the rebuild snapped it down, which was the jump; sand that rose closed over its feet, because a heightfield's contact is one-sided and pushes nothing back up through it — and the character's slope hold, which zeroes a standing character's velocity on a walkable contact, zeroes the backend's penetration recovery with it, so in the model the sand buried a standing walker 15 cm in a minute at 600 and 18 cm in ten seconds at 3,600, and at 8,640 and above went over the capsule's round bottom and it fell through, as the owner did at a week a second on 2026-09-29.

**What the tests hold** (`tests/time_lapse_tests.cpp`, on the committed erg's dunes, no device: the renderer's own cadence rule, `terrain_blend_frame` and fields that arrive on time, as an offscreen run waits for them, or timed as a window times them with the keep-up rule; a frame is four 240 Hz ticks, a host's `follow` before each step). **After every tick's refresh the tile under the walker is within a millimetre of the drawn heights at every sample** — 0.97 mm at a game day a real second over 600 frames, 52 fields and 1,495 rebuilds (4.96 cm under the 5 cm rule). Between two frames the drawn sand moves on and the collision is last frame's until the next tick catches it up, so the stalest a rebuild under the walker finds is the millimetre plus one frame's move of the drawn sand — which the renderer bounds at a quarter of its spacing a frame (0.375 m on the erg's 1.5 m grid) and which measured 13.0 cm at a day a second on the erg (the waves reshaping to a few days' wind, not their travel): 13.1 cm. A standing walker stays on the collision ground to within its capsule's slope offset and the backend's 2 cm padding: 0.07 mm at a day a second on the erg's floor (13.6 cm before it was carried). **Standing at the owner's start at 600** for 1,200 frames, its feet move at most 1.03 mm a frame against the sand's 0.14 and never jump (three jumps of 4.65 cm before). **On rising sand at every rung of the dune ladder** — 600, 3,600, 8,640, 86,400 and 604,800, each where a scan of the erg found the sand rising from the committed time, the pairs timed as a window times them — the walker is never under the collision ground after a refresh, never more than 0.8 mm under the drawn ground after a frame, and never jumps; before, it was buried 15 and 18 cm at the two slow rungs and fell through at the three fast ones, 0.9 m, 95 m and 132 m under. **At the game's own rate the sand is all but still**: ten minutes of real time at a game second a second moved it 8.2 mm at the walker's tile, which was rebuilt 8 times, a millimetre at a time, and nothing else was (none was before). `tests/scene_collision_tests.cpp` holds the rule at the renderer's own bound: a ground rising 0.375 m a frame for three game seconds and falling as fast for three carries a standing walker up 22.5 m and down again, never under the collision ground, within 0.9 mm of the drawn ground, its every frame's move within 0.5 µm of the ground's, and catches a jump from it (lifted 0.31 m) — before, the walker fell through on the first rising frame and ended 28 m under; and on still ground a walker `follow`ed and one only stepped hash the same. A still ground — no time-lapse, or a ground that does not move — is never refreshed and `refresh` returns at once.

Under a live window's time-lapse the pair and blend follow the renderer's clock, which the display drives; a walk over moving sand therefore replays against the sand the replay draws, and only a walk on still ground is guaranteed to replay bit for bit ([apps](apps.md#walking)). The rule for moving sand changed on 2026-09-29 without a new walk version (`view::k_walk_version`), because it changes nothing a still-ground walk does and a moving-sand walk never replayed bit for bit; a recording from before walks over the same sand differently.

## Far from the origin

**A tile 10,000 km out collides as one by the origin does** ([ADR-0053](../adr/0053-world-positions-are-f64-and-the-gpu-sees-none.md), 2026-10-05). The owner walked the endless desert 420 km out and the walk lost motion: the feet were float32, the ground's heightfield was offset by its tile's corner in float32 (a field 420 km out on a 3.1 cm grid), and the height under the feet was asked for at float32 feet, so `walk.max_ground_error_m` was one float step, 3.06 cm ([far from the origin](../experiments/far-from-origin-2026-10-04.md), Part 2). Now:

- **A tile's bodies stand at the tile in f64 and hold small numbers.** The ground's heightfield is a body at its lattice window's first point (`i0 * spacing`, a `WorldPos`) with the field in its own frame from there; the placements' compound is a body at the tile's corner with each piece placed from the corner. The physics world keeps both in double and collides in floats relative to the bodies ([physics](physics.md#far-from-the-origin)).
- **A height is asked for at a `WorldPos`** (`ground_height`, `refresh`): the tile and the cell are found from the point's millimetres in f64, and the fractions across the cell from the point's millimetres less the window's first point's, which are integers — a difference of two numbers within a tile of each other, so a lattice point lands on a whole number exactly, anywhere, and the answer there is the tile source's own float.
- **The window's index is i64 and refused past the source's i32.** The tile source's window is indexed in i32 (`scene_gen::TileSourceOps`), which at the collision's spacing s reaches 2³¹ s: 2.1e9 m at the default metre, 2.7e8 m at the tunable's finest 12.5 cm. A tile past it is refused with a log line rather than asked for the heights of a wrapped index. The pieces' bins and the walker's tile are keyed the same way (2026-11-15, roadmap F11): a piece whose reach passes the i32 tile range is binned on no tile, and a walker past it stands on none, where until then both cast their i64 tile index to i32 and named some other tile.
- **A scene read whole is read where its instances stand** (2026-10-05). A piece's place is the instance as the GPU holds it — its cell and the 3x4's translation column, the cell's local, summed in f64 (`gfx::instance_cell`, `to_world`) — and its rotation and scale the 3x4's linear part; a tile's bins are its bounds taken in the cell's frame and then to the world's millimetres from the cell's corner in f64. Nothing forms the float32 world matrix the renderer does not hold (`renderer::instance_world_matrix`, which this module read until then and which put a box 419 km out 1 mm off, 10,000 km out up to half a metre). `scene_collision_tests.cpp` holds it: a box's face 419 km, 10,000 km and 1e8 m out is met by a ray at the origin's distance to the bit.
- **A streamed placement is read where its generator put it** (2026-10-06). A placement generator's `scene_gen::Placement` carries a `WorldPos` ([scene_gen](scene_gen.md#placements-far-from-the-origin)); the mesh's fit is turned and scaled in float32 (the size of the mesh) and added to it in f64, which is where the renderer stands the same placement (`renderer::instance_translation`), and the compound holds the sum less the tile's corner. Until then the placement was a float32 world position widened in one helper, `placement_position`, marked as the last `ADR-0053 seam` on the way in, and it is gone. **What a prop scattered on a far tile lost to it**: its generator computed its place in float32 world coordinates and asked the ground at float32 metres, so it stood up to half a float's step from where the generator meant it — 1.6 cm at 419 km, half a metre at 10,000 km, 4 m at 1e8 m — on the ground's height at that rounded place, and two pieces meant to touch could open or close a gap of up to a whole step. The collision stood it exactly where the renderer drew it, so what was walked into was what was seen; what was lost was the generator's intent, and the fix was the generators' interface, not this module's. `scene_collision: a streamed placement collides where its generator put it, far out` holds it: a box 16.123456789 m into its site's tile — a place no float32 holds 419 km out — has its west face met by a ray at the origin's distance from the site to 2 µm at 419 km, 10,000 km and 1e8 m.

The far case (`scene_collision: the ground at 419 km, 10,000 km and 1e8 m is the tile source's`) builds the ring round each far site over a tile source whose heights repeat every 16 m, so every site stands on the origin's ground: on the window's 576 lattice points and 576 points between them `ground_height` is the origin's to the bit, a ray straight down onto the backend's field lands where it lands by the origin to the bit, and a character walked ten seconds across a tile's edge is within a millimetre of the origin's walk — measured 0 at 419 km, 1.4 µm at 10,000 km and 85 µm at 1e8 m, where f64 steps by 15 nm and the capsule's step-up and stick-to-floor decisions carry the rounding.

## Owned data

The tiles it holds (a heightfield body and shape, a compound body and shape, and the heights and fields a tile was built with), its copy of what the proxies are cut from when the host did not hand one ([The collision's own copy](#the-collisions-own-copy)), a tree over the copied clusters of each mesh a cut instance places ([A tile's cut reads its share](#a-tiles-cut-reads-its-share)), the proxies (one built shape per mesh and scale, `physics::BuiltShape`, kept for the consumer's life and held by every compound that places them, never in the world's table), the builds ahead (a tile's heights and its compound's built shape, until the tile takes them or the build is dropped), the open placement generators of a streamed scene, and a scene read whole's bins of instances by tile. The bodies and shapes are the physics world's; this consumer is the only thing that makes or destroys them.

**What gets no body.** The terrain's mesh (`SceneData::terrain_mesh`: the ground is the heightfield), a skinned instance (it moves), and since 2026-10-17 **a water body's mesh** — one whose `renderer::SceneMeshInfo::water` is set ([water](water.md#wading)): the walker stands on the ground under the surface and wades by the depth the water capability answers, so the surface is never something to stand on. Meshes are keyed by their index in the scene, and these are the marks read beside it.

**A tree collides by its wood** (2026-10-19, roadmap S66). A mesh that carries the motion contract (`renderer::SourceMesh::has_motion`: a generated tree's sections 35 to 37, [flora](flora.md#motion-attributes)) is a body like any other mesh, but its proxy keeps a triangle only when **all three corners are of a part that stays a collider** (`renderer::flora_part_collides`): only a catalogue `parts` species, and only the parts its structural table flags load-bearing or **collider**, including part zero (`geometry::k_structural_collider`: a shrub's stem at least 1.25 cm in radius at the ground, [flora](flora.md#the-shrub)); with no structural table, a known `parts` species retains the legacy trunk-zero rule (the palm and older broadleaf/conifer contracts). A present flagless table never makes part zero a collider. Catalogue `field` and `none` species contribute no triangles, even on part zero or with a structural flag; unknown motion species contribute none. This decision is made at proxy construction from the catalogue, independently of the motion tunable (G90, 2026-10-26). **The understory** (2026-10-21, roadmap G75): a fern, a grass tuft and a herb have **no body at all** — their part 0 is a root with no geometry and no other part is the trunk or flagged — and a shrub collides by its stout stems alone, never by its leaves, its twigs or a stem a walker bends aside (a dogwood's thumb-thick stems). **What a graphics preset may drop never collides**: a kind whose instances carry a body is never of the `rich` detail tier, and the flora reader refuses a recipe that says it is ([flora](flora.md#detail-tiers)), so leaving a tier out never changes what a walker meets. Fronds, leaves, curtains and twigs are left out — through each corner's part id in the motion vertex records, which are per cluster vertex and so cover every level the proxy is cut from — so the walker walks into a palm's crown, where the renderer's push bends the fronds away from its capsule ([renderer](renderer.md#the-flora-stage)), and is still stopped by the trunk. All three corners rather than one, because a triangle where a frond meets the trunk is the frond's to bend. The rule holds whether or not the trees sway (`renderer.flora.motion`), so a walk collides the same either way. `Stats::flora_triangles_left_out` counts what the proxies left out. Tested by `scene_collision: a tree's fronds are walked through and its trunk stops the walker`: a slab across the path, marked part 1, leaves the proxy, a walker going north passes through it and stops at the trunk's face less its radius.

**The far forest never collides** (2026-11-08, roadmap P62). A far-forest tile's mesh ([renderer](renderer.md#the-far-forest), ADR-0059) is every streamed tree's coarsest form on a world tile — the whole-tree impostor star where the flora container has one — merged into one rigid mesh and drawn as one instance of the load's prefix, and only where the ring's tail does not draw that tile's trees: never round a walker, whose tile the tail always holds. W88 bins the prefix's instances by the tiles their bounds reach, so from then on every far tile was a compound piece of its own tile and of every neighbour its bounds overhang, its cards a crown wide through every trunk and invisible, since the tail was drawing the real trees there. `create` now marks the meshes `SceneData::far_forest` names and gives them no body (`Stats::far_forest_left_out` counts the instances). The trees themselves still collide by their wood, through the authored entry the tail streams. `tests/far_forest_tests.cpp` holds it: a trunk 0.4 m square with a far tile's star of two cards 3 m wide over it stops a walker at the card's face 1.5 m out when the star is binned, and with the star named a far tile the walker passes there and stops at the trunk's face less its radius.

**How it was found** (the owner's v35 walk, 2026-11-07; engine-needs item 9, marks 1 and 6). The walker stood held in open ground at mark 1, (90.35, 104.65), 1.55 m from birch-0's trunk, and at mark 6, (−1473.3, 1225.6), 3 m south of pine-0's. A probe of the v35 scene loaded through engine-view's loader (`read_scene_file`, `authored_rules` at 2160 lines, `load_scene`: 5,335 prefix instances, 21,009 meshes, 11 streamed entries, a far forest of 4,753 tiles merging 89,741 trees), the consumer round each mark and the capsule swept along the recorded push, named the body: at mark 1 tile (0, 1)'s compound, member mesh 18953 "far forest (1, 1)", prefix instance 3279 standing at the tile corner (64, 0, 64) and reaching 1.9 m over the edge into tile (0, 1), its triangle 3 met 2 cm from the capsule with a horizontal normal (−0.999, 0, 0.051), a proxy of 512 triangles whose bounds are the whole tile's 66 × 72 m; at mark 6 tile (−24, 18)'s compound, member mesh 16304 "far forest (−24, 19)", prefix instance 630, its triangle 189 met 9 cm north with the normal (−0.896, 0, −0.444) of a card at the pine. Pushed for two seconds the walker moved 6 mm at mark 1 (1.6 m at mark 6, sliding along the card). With the far meshes left out, the same sweeps meet nothing but the rising ground and the walker walks on 1.84 m into birch-0's trunk at mark 1 and 2.61 m into pine-0's at mark 6, stopped at their wood. None of the brief's suspects was it: the trees' proxies stood where their wood is (birch-0's 67 triangles within 0.76 m of its axis, pine-0's 102 within 0.52 m, against crowns of 3.6 and 5.2 m at the 5 cm cut), at their scale, at their instances. The game's actors and the player's body were left out of the probe (no `--game`, no `--player`): neither is static collision, and the hit is a prefix instance's.
**The proxies are cut from the collision's own copy** ([below](#the-collisions-own-copy)), never from the scene's float streams after `create`, which a host is then free to give back.

**Vines and cover never collide** (2026-10-21, roadmap G76, G78; [cover](cover.md#collision)). A climbing plant or organic cover is its host's companion mesh, and the cover capability emits it under the same motion contract: part 0 a root with no geometry, every stem, leaf, film, cushion, tuft, bracket and cap on a later part with no structural flag. So the rule above leaves every one of its triangles out of the proxy and the companion gets no body at all — a rock's moss does not trip a walker, a wall's ivy does not stop one — with no code here that names the capability.

## The collision's own copy

(2026-11-15, roadmap T138; `include/systems/scene_collision/proxy_source.h`.) **A proxy is cut from a copy the collision keeps, not from the scene's float geometry.** Until T138 `cut_proxy` read the scene's merged float positions, packed triangles and per-vertex source indices (`SceneData::lod.mesh`) every time a tile asked for a mesh at a scale it had not cut yet, so a host with a walker had to keep all three for the session — about 2.1 GB of host memory on the forest's staging, all of it resident — while the renderer had measured everything it needed from them at the upload ([renderer](renderer.md), "The float geometry goes too where no collision reads it"). Now `ProxySource::build(scene, mesh_error_m)` copies, once, before anything gives those streams back, exactly what a cut can select, and `SceneCollision::create` is handed it (`proxies`) or builds its own from the scene there and then:

- **Only meshes that can have a body**: one the scene's own instances place (not a skinned one) or a streamed entry names; never the terrain's, a water body's or a far forest tile's ([What gets no body](#owned-data)).
- **Only the clusters a cut can select.** A cut takes a cluster when its own error is within the threshold and its parent's is not, so every cluster a threshold `t` selects has a parent's error above `t`; the copy keeps a mesh's clusters whose parent's error is above its **floor**, and every cut at or above the floor is in it. The threshold is `mesh_error_m` over the placement's largest scale, so the floor is `mesh_error_m` over the largest scale the mesh will be placed at, less 1% for the two ways that scale is computed: the scene's own instances say theirs (`InstanceDesc::scale_max`), and a streamed entry's tile, which the load cannot see, is allowed **`k_copy_scale_headroom` (4) times the mesh's fit** — past every scatter range and tree recipe in the tree, and two DAG levels finer than the default cut. A placement larger than that is cut at the floor instead, coarser than `mesh_error_m` by the ratio, and counted (`Stats::proxies_coarsened`), as is a consumer whose own `mesh_error_m` is finer than the copy's (engine-view builds the copy at the smaller of the walk's and the draw's).
- **Only the triangles a proxy keeps**: a tree's wood (`renderer::flora_part_collides`), decided once at the copy, since it depends on the mesh and never on the scale; the cut still counts what each selected cluster left out (`flora_triangles_left_out` is what it was).
- **Compacted**: a cluster's points (position and weld key, 16 bytes) are only those its kept triangles use, its triangles keep the scene's packing of three 8-bit corners (4 bytes, and 2 more for the first corner's flora part, which the debug draw reads), a cluster record is 24 bytes (40 from W272, which gave it the sphere a cut to one tile tests, until W286 moved that to the meshes that are cut: [The sphere only where it is read](#the-sphere-only-where-it-is-read)), and one that keeps no triangle is 12 (below).

**A proxy cut from the copy is the proxy the scene's floats gave, word for word**, at any threshold at or above the floor: the same clusters in the same order, the same triangles, the same weld keys, so the remap meets the same first vertex of every key. The suite's answers are unchanged (the 3 m ball's 510 triangles and 4.2 cm, every walk's stop, `world_query_tests`' pinned hash of five casts and three supports queries), and `scene_collision: a scene whose floats are gone collides from the collision's own copy` builds a scene twice, copies one and releases its floats (`renderer::release_uploaded_streams` with `HostReaders::none`), and holds every held proxy against the old cut of the other's floats, vertex for vertex and index for index, then walks a character into the wall it holds and stops it at the face less its radius (0.06 s in `msvc-release`); a consumer asking for an error of zero from a copy built at 5 cm cuts the floor and counts both proxies. A tile's own mesh ([A tile's meshes](#a-tiles-meshes)) goes through the same cut: `tile_proxy_for` copies the one mesh it loaded into scratch at the one threshold it asks, so there is one cut, not two.

**What it weighs** (engine-view's load logs it: `the collision's own copy`, with `bytes`, `scene_float_bytes`, and the clusters and triangles kept of the copied meshes'). Measured 2026-11-15 with `--collision-draw` offscreen, `msvc-release`, the machine shared with other agents' builds and GPU work (the bytes do not depend on it):

| Scene | Copy | The scene's float streams | Share | Clusters kept | Triangles kept |
|---|---|---|---|---|---|
| `content/test-scenes/streamed-forest` (13 meshes, trees streamed) | 2,037,574 B | 61,154,772 B | 3.3% | 1,728, and 48,822 emptied, of 54,053 | 65,217 of 1,914,726 |
| `content/test-scenes/grove` (4 meshes) | 78,570 B | 5,821,308 B | 1.3% | 60, and 1,685 emptied, of 4,109 | 2,177 of 233,208 |
| the test's 3 m ball at 1.7 times its size and a wall | 33,160 B | 239,984 B | 14% | 25 of 180 | 1,984 of 16,312 |

What makes a forest's copy small is the wood, not the floor: a generated tree's DAG is coarse enough that most of its clusters have a parent's error above the 1.2 cm floor a headroom of four gives a 5 cm cut, but nearly all its triangles are leaves, needles and twigs, which no proxy keeps (3.4% of the streamed forest's triangles are wood). A cluster that keeps none of its triangles is still selected by some cut, and the cut counts what it leaves out, so it is kept as an **emptied** record of its two errors and that count (12 bytes; `ProxySource::Emptied`) rather than a cluster's 24 (40 since W272): on the streamed forest 48,822 of them, 586 KB of the 2.0 MB (they were 1.2 MB of 2.6 as whole records). At the streamed forest's share the forest staging's 2.1 GB of floats leaves a copy of about 70 MB. The copy is held for the session, like the descriptors; a copy by page with the world's tiles, or proxies built at the content build, is the next cut if a world's copy grows large.

**What a host does** (engine-view, [apps](apps.md#walking)): `view::copy_collision_geometry` builds the copy after the GPU scene is made and before `attach_page_source` or `view::release_host_geometry` can take the floats, when a walker will walk (`interactive.on`) or `--collision-draw` will draw; the walker (`Walker::start`) and the draw (`CollisionView::create`) are handed it, and the release passes `HostReaders::none` in every session. A walker over a `--stream` scene had been cutting from the arrays `attach_page_source` had already emptied; it now cuts from the copy too. `engine-view: a walk into a ruin's wall is stopped at the wall` (`apps/engine_view/tests/walk_ruins_view_tests.cpp`, on a device) holds it end to end: the walk logs the copy and the release with `kept_for=nothing`, is stopped at the wall's face less its radius, and replays to the same trajectory offscreen.
## Structures

(2026-11-14, roadmap S89; plan [14 §14.4](../plan/14-structures.md#144-walkability-and-collision).)
**A building is a placement, so it collides as every placement does, and nothing here names one.**
A house the village filler stands ([village](village.md)) is a mesh its tile hands as a recipe —
the building description — so its proxy is built from that recipe with no device
([A tile's meshes](#a-tiles-meshes)): the house's own LOD DAG cut at 5 cm and welded. That is the
shell's walls with their thickness, the inner walls, the floors and the stair's treads as the
mesher made them, and a doorway is open because the proxy is the surface and never a hull
([Why this shape](#why-this-shape)). A hand-authored description placed by a scene file, and an
imported glTF house, get the same proxy by the same path. What a walker needs of the building is
therefore the **mesher's** to give — a door at least 0.8 m wide and 2.0 m high, a riser under the
walker's 0.35 m step, headroom over a stair — and plan 14's table is held by the description's
validators, not here.

`tests/structure_walk_tests.cpp` (where the village and the structures capabilities are linked;
no device) holds it on a streamed scene of one village entry and no terrain: the walker starts on
the lane, follows the house's own way through it ([village](village.md#the-way-through-a-house)) —
the path, the doorway, each room's doorway, the stair — and must reach every point, ending on the
upper floor at a window, standing; and a second walker set down on the pad beside the doorway and
walked at the house is stopped at the wall's face, a capsule's radius short of it — the face being
the plot's own setback behind its front, read from where the plan put the door, since a grown
village sets each house back by its own draw. A second case stands each two-storey house type the
rural filler builds alone on the floor (a test generator hands the filler's own description on
one tile) and walks a capsule up its stair, from a step before the first riser to a step past the
last, for three seeds a type; it is the case that found a stair whose upper floor ended over its
first riser ([dwellings](dwellings.md#the-stair)).

**Not built of S89**: a no-collision flag per part (a thatch fringe or a rope's strands are walls
where the proxy keeps them), kinematic bodies (a door's leaf), and the nav agent held to the
walker's numbers ([Not yet](#not-yet)).

## Props

(2026-11-17, roadmap P45; [apps](apps.md#props-the-objects-a-game-places).) **A prop a game
places is a static body the walker stops at, while the tile it stands in is held.** A host hands
its props with `SceneCollision::set_props` — each a `PropBody`: a key (a game prop's id), a scene
mesh, the origin as a `WorldPos`, a turn, a uniform scale and the body the scene declared
(`renderer::PropCollider`, from `engine.scene.Prop.collision`) — on the tick they changed, and
`update_props` runs on every tick after the ring's update and before the step. Three bodies:

- **The mesh** (the default, `collision` absent): the prop's own LOD DAG cut at
  `walk.collision.mesh_error_m` and welded — the proxy every placement gets, at the prop's scale,
  through the same cache (`proxy_for`), so two crates share one shape — placed where the renderer
  stands the instance: the mesh's fit through the turn and scale, its offset added to the origin in
  f64. The collision's own copy keeps every prop mesh that collides by its mesh, at the streamed
  entries' headroom over its fit, since no load placed it and a module may scale it
  ([The collision's own copy](#the-collisions-own-copy)).
- **A box** (`"collision":{"shape":"Box","half_extents":[x,y,z],"center":[x,y,z]}`): metres in the
  prop's frame at scale 1, scaled by the module's scale — for a prop whose mesh is thin, open or
  heavy, where a box is what a walker should meet.
- **None** (`"shape":"None"`): a marker, a curtain.

**A body a prop, not a piece of its tile's compound.** A module moves one prop at a tick, and a
compound would be built again whole for it, with every other piece of the tile; a prop's body is
made, moved and let go alone. **Made with its tile, let go with it**: `update_props` gives a body to
every prop whose tile is held (`covers` its origin) and has none, and takes it from one whose tile
went, or which a later `set_props` left out or gave another shape (mesh, scale or collider) — all
let go first, then made, each in key order — so the bodies, their ids and a walk that touches one
are the same in a replay (the ring's rule, [Why this shape](#why-this-shape)). A prop handed again
unchanged keeps its body. **A prop that only moved is moved**, never made again: its body is put at
the new place (`set_body_transform`), and if the new place is off the held tiles it is let go. The
broadphase is rebuilt once an update that made or let go a prop's body, for the reason the tiles'
is (a removed body's node comes back only with a rebuild), and **never for a move**. A box is made
static and, at its first move, made once again as a kinematic body in `Layer::Kinematic`, the tree
the physics library keeps for things that move, then only moved; a mesh's proxy has no inside, the
library moves it only as a static body, so a moving mesh prop is moved where it is, in the static
tree, whose nodes over its path stay widened until the next tile that comes or goes rebuilds the
trees. A prop declared `None` is not kept past `set_props`. A cast that meets a prop is
`HitKind::prop`, its `instance` the prop's key.

### What a moving prop costs

(2026-11-18.) The case `scene_collision: a prop moved every tick costs the walker's tick a move,
not a rebuild` (`tests/far_forest_tests.cpp`; no device; 0.4 s in `msvc-debug`) stands N
crates on the held tiles round a standing walker, moves k of them a centimetre a tick, and times
300 ticks of what the walker's host does at 240 Hz — the ring's update, the props' list built and
handed when one moved (`walk.cpp`), `update_props`, the character's step — one tick at a time. It
asserts that a move makes no body and that a tick allocates nothing in steady state. Medians of a
tick in microseconds, the lowest and the median of three runs, "before" each move a body made again
and the broadphase rebuilt; `msvc-release` with the machine at 37 to 76 % CPU, `msvc-debug` at 76
to 100 %, with about twenty-five other rows building and testing, so upper bounds; against the
tick's 4,167 µs:

| N | k | collider | release before | release after | debug before | debug after |
|---:|---:|---|---:|---:|---:|---:|
| 30 | 0 | mesh | 2.4 / 2.4 | 2.4 / 2.4 | 37 / 52 | 50 / 53 |
| 30 | 1 | mesh | 11.3 / 11.5 | 3.9 / 3.9 | 303 / 340 | 72 / 74 |
| 30 | 30 | mesh | 40 / 48 | 14 / 14 | 781 / 857 | 291 / 295 |
| 300 | 0 | mesh | 2.5 / 2.5 | 2.5 / 2.5 | 38 / 57 | 58 / 59 |
| 300 | 1 | mesh | 74 / 75 | 12.6 / 12.8 | 2,404 / 2,484 | 142 / 145 |
| 300 | 30 | mesh | 104 / 104 | 21.6 / 22 | 2,792 / 3,184 | 366 / 373 |
| 300 | 30 | box | 103 / 104 | 18.8 / 19.7 | 2,921 / 2,991 | 318 / 329 |
| 300 | 30 | none | 15.6 / 15.6 | 4.7 / 4.7 | 172 / 173 | 73 / 77 |

Before, one animal moving among 300 standing props cost the walker's tick 75 µs in release (2.4 ms
in debug, more than half the tick), nearly all of it the broadphase rebuilt over every body for one
move — and that over this case's bodies alone: a walk's broadphase also holds every held tile's
ground and placements, which the rebuild walks too. After, a move is the body put at its place,
about 0.3 µs a moved prop in release (k = 30 against k = 1), and what a moving prop still costs
beside it is the hand-over: the host builds and hands the whole list when any prop moved, and
`update_props` walks it against the held set (the 300-prop row's 9 µs over the 30-prop row's at
k = 1 in release). That walk is linear in the props that exist; a hand-over of only the props that
changed is the next step if a game moves many props among thousands. The debug k = 0 rows run no
new code; their difference is the machine's. No tick allocated, before or after.

**What a game with moving creatures should declare**: a box (`"collision":{"shape":"Box",...}`)
the size of the creature's body, which after its first move is a kinematic body in the tree the
physics library keeps for things that move, or `None` for a creature the walker should pass
through (a bird, a fish, an insect), which costs nothing past the hand-over. Declaring nothing gives
it the default, its mesh's proxy: right for a prop that stands, and for a creature it is a static
mesh body moved every tick, which widens the static tree the tiles' ground and placements live in
until a tile comes or goes, and stops the walker on every limb of the mesh rather than its body.

**A kinematic body is a surface like a static one** (2026-11-18): every query that asks what
stops or carries the walker, or what a module's cast hits, takes `scene_collision::k_scene_surfaces`
— the static layer and the kinematic one, every body the collision makes and nothing else in the
world. They are a module's `Walker::cast`, the camera's boom (`cast_boom`), a drop's and a
teleport's highest surface below (`Walker::drop`), the moving ground's "standing on the ground"
ray (`follow`) and a piece's top support (`piece_supports`). Until then they took the static layer
alone, so a box made kinematic by its first move dropped out of all of them while the walker's
capsule, which meets every layer but `Query`, still stopped at it: a module's cast met what stood
behind the crate, the boom passed through it and a teleport onto it landed under it. A door, a
kinematic box too, is met the same way: the boom stops short of a closed door rather than passing
through the leaf. `scene_collision: a moved box prop is met by the walker's and a module's casts`
holds it, a ray down onto the box and a sphere at its face before and after it moves; the same
case hands one key twice and holds that the first handed is kept (`Stats::prop_duplicates`) and no
body is left behind.

### A prop's proxy

(2026-11-18, a review of P45.) **A mesh prop's proxy is one a mesh and rounded scale, built off
the tick, and let go when no prop names it.** Until then a body's proxy came from `proxy_for`, the
placements' cache, keyed by the exact float bits of the scale `decompose` read back out of the
turned and fitted matrix: a miss cut the proxy and built its mesh shape inline on the walker's tick,
each new module scale (rocks placed at 0.8 to 1.2) was a new build, and every entry was kept for the
consumer's life. (The review's further worry, that a fresh yaw would miss because a turned column's
length is 1 only within an ulp, did not hold on the base: ten yaws at two scales made two proxies,
`msvc-release`. The key is now free of the turn by construction.) Now props have a table of their
own (`SceneCollision::PropProxy`):

- **The key is what makes two proxies the same**: the scene mesh and the module's scale rounded to
  a step, and nothing of the turn. The proxy's scale is the module's times the fit's own column
  lengths (`decompose` of the fit alone), its turn the prop's times the fit's, so the yaw never
  reaches the key. The step is `mesh_error_m / (2 reach)`, where the reach is how far the fitted
  mesh can stand from its origin (its 16-bit grid's cube through the fit, an upper bound), rounded
  to the nearest and anchored at 1, so a prop at its own size is exactly scale 1: the body is built
  and placed at the rounded scale, which moves no point of it more than a quarter of the walk's
  error off the drawn mesh, on top of the cut's own error. For the walk's 5 cm a metre crate's step
  is 0.020, a 3 m boulder's 0.007; props scattered at 0.8 to 1.2 are at most 20 and 60 proxies. A
  scale within the step keeps the body; a new step is a new shape (a body let go and made).
- **A declared prop's proxy at its own size is built at the load** (`create`, from
  `SceneData::props`): the scene names what its game may place, and the first placement of one at
  scale 1 costs the tick nothing. Those stay resident for the consumer's life.
- **Any other is built on the job system** `create` was handed, and the prop's body is made at the
  `Config::prop_build_updates`-th `update_props` after the one that first wanted it (engine-view's
  walk: `k_walk_prop_build_updates`, 12 ticks, 50 ms at 240 Hz) — taken ready, waited for if a
  worker is still on it (`Stats::prop_proxy_waits`), built there if none started it
  (`prop_proxy_inline`). **A count of updates, never a clock**, so the body is made at the same tick
  in a recording and its replay whatever the workers did, and with no job system at the same tick
  too (built on it). **A proxy a worker finished early still waits for its update** (2026-11-20):
  the update is asked first, built or not, so neither the body nor the ids of the bodies made after
  it move with the worker's speed; until then a finished proxy skipped the question and its body
  came at the next update, at 240 Hz the second or third (`scene_collision: a proxy a worker
  finished early still gets its body at its update` gives the worker a quarter of a second before
  the first update and holds the body to the twelfth and the next body's id to the one a run with no
  workers gives it). For those 12 ticks the new prop has no body: the walker can pass through a prop
  of a mesh and size never placed before for a twentieth of a second after it appears. A host with
  no job system and the tests' default (`prop_build_updates` 0) build it on the update that wants
  it, as before.
- **A drop, a teleport and a walk's first tick take every pending proxy in reach now**
  (`update_props(true)`): each mesh prop on a held tile whose proxy is not ready has it built at that
  update, or waited for if a worker has it, and its body made there. Those are the updates that
  look for every body at once (a drop casts straight down for the highest surface), and before
  2026-11-18 a drop onto a boulder of a new size met the floor under it and left the walker inside
  its shell for the twelve ticks. It is a step of the tick sequence, never a clock: engine-view's
  walker passes it at a drop and at the first step after one (walk.h `set_props`), a replay drops
  and steps at the same ticks, and so takes the same proxies at the same update. Its cost is the
  build on that tick, which a drop already pays for the ring's tiles.
- **A save holds no proxy state, and needs none.** When a body appears depends on the table's
  history (which keys are resident, which are pending and until which update), and a fresh consumer
  has none of it. But engine-view writes a game's state only when the session finishes
  (`--game-state`, game_runner.h `finish`), so no session continues past its save, and a walk
  restored from one begins, as every walk does, with a drop, which takes every proxy in reach: from
  that update the resident set is the props in reach and the declared, what a session that had
  walked there holds too, and every body in reach is made. A replay restores from its recording's
  header and makes the same drop at the same tick, so it matches the recorded session. What would
  differ is a session that continued past a save, which nothing makes: there, a prop whose proxy was
  pending at the save would get its body at the restore's first tick instead of up to
  `k_walk_prop_build_updates` ticks later. A save taken mid-session would have to carry each pending
  proxy's remaining updates (roadmap P63).
- **Let go when no prop in reach names it, so with the tiles**: at an update whose props' set
  changed, whose ring moved, or at which a prop moved off the held tiles, each proxy is counted over
  the held props **whose tile is held**, and one none of them names (and not declared) goes, a proxy
  a job is still building kept aside until the job returned (`Stats::prop_proxies`,
  `prop_proxy_builds`, `prop_proxies_freed`). So the table is bounded by the props round the
  walker, not by the ground it walked: until 2026-11-18 it was counted over every prop handed, and
  a proxy built while its prop was near stayed until the game stopped handing the prop. Coming back
  builds it again, its body at its promised update, which is the price: a walker going to and fro
  across a tile's edge rebuilds a new size's proxy each time the ring lets the tile go (the ring's
  hysteresis bounds how often). A body holds the backend's reference to its shape (`adopt_shape`), so a
  proxy let go never takes a body's shape with it.

The placements' proxies (`proxy_for`, a tile's pieces) keep their own cache, built on the
collision's workers ahead of the ring; they are bounded by the scene's meshes and the generators'
scales, and are not this rule's. What an imported or hand-authored asset gets: the same, by its
mesh's grid and fit, with nothing declared beyond `engine.scene.Prop`; a scene with no mesh props
builds nothing at the load and pays nothing on the tick.

Six cases hold it (`tests/far_forest_tests.cpp`, no device). `a mesh prop's proxy is one a mesh
and rounded scale, whatever its yaw, and goes when no prop names it`: one crate at ten yaws at its
own size and at 1.1 is one build, for 1.1; 1.103 keeps the body and builds nothing (with the
rounding and the letting go switched off it fails: three bodies made, three builds, three proxies
resident after the props went and none let go); the walker stops at the rounded crate's face within
a quarter of the error; and handed none the 1.1 proxy goes while the declared one stays (0.4 s in
`msvc-debug`). `a prop's proxy is built off the tick, its body made at the update promised` (1.9 s):
a declared boulder at 1.2 gets its body at the twelfth update after its hand-over, with workers and
without. `a drop takes every pending prop's proxy now, so it lands on a boulder` (0.3 s in `msvc-debug`): the boulder at
1.5 handed on a walking update has no body yet and a ray straight down meets the floor; the drop's
update after it makes the body, and the ray meets the boulder's top within the cut's error; handed
at the drop itself it is built there; with workers and without. `a restored walk's first update has
the bodies the saved walk had` (0.3 s): four props, three at sizes of their own, handed to one consumer and
updated twenty times, and to a fresh one at a drop's update, give the same bodies, the same proxies
resident and the same tops to the bit. `a prop's proxy goes with its tile,
and comes back with it` (0.2 s): a boulder at 1.2 still handed, the ring moved a kilometre away, loses its
body and its proxy while the declared two stay, and back it is built again. `a prop of a new mesh arriving mid-run costs the walker's tick no build` (0.4 s) measures
it: 300 crates of which 30 move a centimetre a tick, and at tick 100 a boulder 3 m across (17,958
triangles; the collision's own copy of it keeps 3,322) handed with them. Microseconds of a tick,
`msvc-release`, two alternating runs, with the machine at 38 to 66 % CPU and other rows building:

| the boulder | the arrival's tick, before | after | the worst tick after it, before | after | its body, before / after |
|---|---:|---:|---:|---:|---|
| at its own size (declared) | 342 / 382 | 87 / 86 | 32 / 32 | 30 / 40 | at once / at once |
| at 1.37 | 641 / 614 | 41 / 74 | 66 / 35 | 329 / 309 | at once / 12 updates on |
| at 1.37, no job system | — | 53 / 30 | — | 642 / 698 | — / 12 updates on |

Before, the proxy was cut and built on the arrival's tick: 0.3 ms at the boulder's own size and
0.6 ms at a new one, both on the tick, with the body made beside it. After, a declared prop at its
own size costs the arrival's tick its body (the remaining 86 µs: the body made and the broadphase
rebuilt round 301 bodies); at a new size the arrival's tick hands the build to a worker and the
tick twelve updates on makes the body, waiting there for the 0.2 ms of the build a worker had not
finished — the case's ticks run back to back, not at 240 Hz, so its twelve updates give the worker
about 0.3 ms where a walk's give it 50 ms, and in a walk that wait is nothing. With no job system
that tick builds it, as the arrival's tick did before. No tick of either case allocated in steady
state. The ticks that do not change the set (the move-cost case's rows above) were first measured
from two pairs, one of which put the one-mover rows 3.6 to 4 µs slower after; settled on
2026-11-18 by five alternating pairs, before (main without this work) and after (with it and the
doors), the same two `msvc-release` binaries throughout, the machine at 100 % CPU with 5 to 11
compilers running beside every run. Medians of each run's tick median, µs, and the spread of the
five:

| props, moving | before | after | after against before, pair by pair |
|---|---:|---:|---|
| 30, 1 | 6.6 (6.2–6.7) | 6.4 (5.5–6.6) | one slower, four faster: not shown |
| 300, 1 | 21.1 (17.3–22.5) | 18.2 (15.3–18.7) | faster in all five, by 2.0 to 5.3 |
| 300, 30 | 35.7 (33.3–38.7) | 30.8 (29.8–33.9) | faster in all five, by 2.5 to 5.3 |
| 30 and 300, none moving | 4.2–4.3 | 4.2 | the same |

So there is no constant cost a tick now pays: the one-mover rows' slowdown was not there, and the
rows whose props move are a few microseconds faster, which keeps its sign in every pair. Where
that comes from was not taken apart; the moving path now compares a key `set_props` computed once
(the rounded scale's, with a one-entry cache for a run of props of one mesh and scale) where it
read the scale back out of the turned matrix for each moved prop.

**What props and doors keep resident** (2026-11-18; a game's memory at its start is a budget). A
prop's proxy is one a (mesh, rounded scale), never one an instance: its physics shape (the
library's own count) and its entry, `Stats::prop_proxy_bytes`. Measured in `msvc-debug` on the
cases' meshes: the 1 m crate and the 3 m boulder, both declared and built at the load, 5,272
bytes together; the boulder at 1.2, a size of its own, 9,112 more. **Before the first frame** are
only the declared props' proxies at their own size, one a declared prop, which `create` builds
from `SceneData::props`; every other is built when a prop in reach first wants it (a drop takes
them at once) and let go with its tile, so what stays is bounded by the distinct sizes among the
props round the walker, not by the props placed. A door keeps its `DoorBody` (88 bytes, pinned in
the size table) and two physics ids (16 bytes) for as long as it is held — a handed one until the
next `set_doors`, a scene's declared one from the first time a held tile holds its piece for the
rest of the session — whether or not its tile is held, because its state is the world's, so these
are bounded by the scene's leaves; a streamed tile's, which stands and has no state of its own,
only while its tile is held, so these are bounded by the ring (2026-11-20; "Doors"); its leaf's
record in a building's container is 48 bytes (`geometry::ClusterFileDoor`), loaded with the mesh
and kept again in each proxy of that mesh (one a mesh and rounded scale, not one a placement);
and while its tile is held, one kinematic box body of the physics library, the same as a box
prop's. **Nothing of a door exists before the first frame** but the records inside the meshes the
load reads anyway: a declared door is made at the first step after its tile comes in, so a
village of 30 leaves keeps 30 × 104 bytes of doors once it has been walked through, and a tile
with 30 leaves costs its first step the 30 records' walk, 30 bodies and one broadphase rebuild
([What a door costs](#what-a-door-costs)). A scene with no props and no doors keeps none of it.

`scene_collision: a game's prop stops a walker, by its mesh or its box, while its tile is held`
(`tests/far_forest_tests.cpp`, beside the far forest's case, whose scene is built the same way; no
device) holds the rest: a crate a metre on a side declared as a prop and placed by nothing stops a
walker going north at its face less the capsule's radius; handed again unchanged nothing is made;
moved 3 m the body is moved, nothing made or let go, and it stops the walker there; at twice the
scale the face is a metre out; a declared box 0.25 m deep stops it at the box's face, and moved
twice it is made again once, as a kinematic body, and stops the walker at its new place; `None` and
a removal let it through; the ring moved a kilometre away lets the body go with the tile, and back
it is made again; a cast names the prop by its key.

## How an instance collides

(2026-11-28, roadmap W206; the Toronto proof of concept's gap G-T37, its first clause.) **A
scene's instance says what a prop says**: `engine.scene.Instance.collision` (version 5) is the
prop's own `PropCollision` — absent or `Mesh`, its mesh's proxy, as every instance had until
then; `Box`, a box the scene declares; `None`, no body — read whole and streamed alike:

```json
{"mesh": 3, "translation": [412.5, 0, -88.0], "yaw_deg": 17,
 "collision": {"shape": "Box", "half_extents": [9.5, 21.0, 6.25], "center": [0, 21.0, 0]}}
```

- **The box is in the instance's frame**: metres at scale 1 about its `translation`, turned by its
  `rotation` and `yaw_deg` and scaled by its `scale`, never through its mesh's fit (a prop's is in
  the prop's frame the same way). Its shape is its twelve triangles as a mesh shape
  (`box_proxy_for`), a piece of its tile's compound beside the proxies, so a walker, a cast and a
  module's supports meet it as they meet any piece (its supports are its top). One shape a box:
  the reader gives every box instance an entry of its own in the scene's table
  (`SceneDesc::colliders`, carried to `SceneData::colliders`), numbered from 1 in two bytes
  (`SceneInstance::collider`, `SceneData::instance_colliders`), and refuses past 65,535 boxes or a
  half extent at or under zero, naming the instance. **The mesh is never cut**: no proxy of it is
  cut, built or built ahead for that instance, and the box is binned by its own bounds, not the
  mesh's. (The collision's own copy still holds the mesh's clusters, as it holds every placed
  mesh's: a mesh only box and `None` instances place could be left out of it, which is not done.)
- **`None` is no piece, no bin and no build**: the walker, a module's cast and the supports pass
  through it. Every `None` instance names one shared entry.
- **Streamed, the same**: the reader writes the instance's number into the authored set
  (`engine.scene.AuthoredInstance.collision`, in the padding after `forms`, so the record is 64
  bytes still), the `authored` generator hands it on every placement of the instance in every
  ring (`scene_gen::Placement::collider`, in the two padding bytes after `handoff`, so a placement
  is 64 bytes still), and a tile's gather reads it there: a `None` is left out after its disc (so
  what the entries after it keep off is the drawn tile's either way), a box is the box at the
  placement's origin. No other generator sets it.
- **The builds ahead skip both** (W200's proxies built ahead round the walker or the flying
  camera): an instance declared a box or none gets no row, so nothing is handed over for it
  (`Stats::proxy_ahead_declared` counts them at `create`).
- **A scene that declares nothing is the bytes and bodies it was**: both tables are empty, the load
  keeps no per-instance number (it pushes one only for a scene that declares a body), and every
  piece is the proxy it was.

**A box turns, and a body is several boxes** (2026-12-02, roadmap W220; the Toronto proof of
concept's G-T68, where a building on a grid 16 degrees off east sat in a mesh whose x is east, so
its box was up to a fifth wider than its outline, and every massing part rode a hidden anchor
instance of its own: 439 for 408 buildings). `PropCollision` version 2 adds, all optional:

```json
{"mesh": 7, "translation": [412.5, 0, -88.0],
 "collision": {"shape": "Box", "half_extents": [12, 21, 5], "center": [0, 21, 0], "yaw_deg": 16,
               "more_boxes": [{"half_extents": [6, 40, 6], "center": [4, 61, 0], "yaw_deg": 16}]}}
```

- **`rotation` and `yaw_deg` turn the box about its own `center`** in the instance's frame —
  `rotation` (a quaternion, x y z w) and then `yaw_deg` degrees about +y, the instance's own
  spelling — and the instance's translation, turn and scale then place it as before. A `rotation`
  that is not unit length is normalised without a message; one that is not finite, or no longer than
  1e-6 (`k_epsilon`, the length at which `normalize` gives up and answers no turn), is refused with
  the instance, the further box or the prop named (W270). `half_extents`
  are along the box's own axes: a block 24 by 10 m turned 16 degrees is `half_extents` [12, h, 5]
  and `yaw_deg` 16, not the 25.8 by 16.2 m box round it. The yaw's half angle is taken by
  `portable_sin_cos`, so a turned box is the same bits on every compiler. A turned box under a scale
  that is not uniform is sheared, as its mesh is.
- **`more_boxes` are the body's further boxes**, each written as the first is (`half_extents`,
  `center`, `rotation`, `yaw_deg`): an L-shaped building's second wing, a podium's tower. The body is
  **one shape** of twelve triangles a box, one piece on its tile, built once as the one box was
  (`box_proxy_for`), binned by the bounds of every box's turned corners; `box_shapes` counts bodies
  and `box_triangles` their triangles. In the scene's table a body is a run: the entry the instance
  names carries `PropCollider::parts` (the number of boxes) and the rest follow it, so a streamed
  placement still carries one number in its two bytes and a tile's gather finds the whole body from
  it. Every box counts against the table's 65,535, and a body whose run would cross the table's end
  is refused whole, its instance named. **One body has no cap of its own** (weighed 2026-12-23,
  W270): a cap would be a most boxes one instance may carry, under the table's, past which the read
  is refused. An instance alone in its scene may carry all 65,535 today, one shape of 786,420
  triangles. That is 1.3 to 1.7 s of one thread at the tile's first activation, an estimate
  stretched 4.25 times from the proxy of one mesh of 185 k triangles (460 to 600 k triangles a
  second, measured 2026-11-26 with other processes on 91 to 99 % of the machine, "Mend 1" of
  [A scene of authored meshes](#a-scene-of-authored-meshes)); a measurement on boxes is owed. It is
  not capped because the triangles, and the wind field's obstacles, are the boxes' whoever carries them: a cap
  would send an author back to spreading one building over hidden anchor instances, which is what
  `more_boxes` ended, and the largest body it was asked for is a building of a few masses. What a
  body of thousands costs is that it is built in one piece and is one piece on its tile, so a walker
  near any of it pays for all of it: declare a district as its buildings. `more_boxes` belongs to a `Box` (on a `Mesh` or a
  `None` the read is refused), and a **prop's body stays one box**: a prop's box turns (its body is
  the box's own turn in the prop's frame, then the prop's), and a prop that lists more is refused, since a prop's box is
  the backend's box body that a game may move.
- **A body written before is read as it was**: no turn is the identity, which gives back a box's
  half extents to the bit, and no further box is a run of one. A case pins it (`a present-day
  declared box walks the states it walked`: the walker's 1,200 states against the declared box
  folded to one word, taken on the tree before W220), against the box as a struct and, since W270,
  against the body read from a file that writes `shape`, `half_extents` and `center` alone.
- **The wind field reads them alike**: every box of a body is an obstacle of its own, turned by its
  own turn ([wind_field](wind_field.md#the-wind-at-a-place-as-it-is-read)). The field's boxes stand
  upright, so a tilted box is its eight turned corners' extent, and one turned a quarter about x or z
  stands on its turned footprint (W270, 2026-12-03).

**What an author writes.** A building whose massing is one rectangle: one box, its `half_extents`
its outline's half width, depth and height, `yaw_deg` the angle between the outline's long side and
the mesh's x (positive turns +x toward -z, as an instance's yaw does). A building of several masses:
the largest as the box and each other as one of `more_boxes`, each with its own centre and turn,
on the one instance that draws the building; no anchor instance is needed. The fixture is
`content/test-scenes/turned-boxes/` ([its README](../../content/test-scenes/turned-boxes/README.md)).

**How an author chooses.** The proxy is right where the walker should feel the surface's shape: a
ruin's broken top, a doorway it walks through, a stair, a curb, a bench. A box is right where the
mesh's detail is only drawn: an imported building's facade, whose reveals, sills, cornices and
mullions are each a few hundred triangles of proxy a walker would only scrape along, and whose
proxy is the dearest thing a landing builds (the Toronto city's 1,332 proxies of 13.57 M triangles
at 5 cm, [A scene of authored meshes](#a-scene-of-authored-meshes)). So a building's **outline** —
its footprint extruded to its roof, as the proof of concept asks for — is a box, and the parts of
it a walker uses are instances of their own collided by their meshes: the steps up to its door,
the arcade it walks under, the plinth it sits on. A building that is open (a doorway in, a
courtyard, a portico) is not one box: declare the solid masses as boxes on instances of their own,
or keep its mesh. `None` is for what a walker passes through or never reaches: a canopy over the
street, a sign, a mesh of windows' glow, a roofline's ornament, a tree's crown drawn as its own
instance.

**What the walker then stands on.** A box's top is a flat roof at `center.y + half_extents.y`
times the scale, and its sides are sheer: the walker is stopped at the box's face less its radius,
a metre proud of the facade if the box was drawn a metre proud, and stands on the box's top, not on
the roof's drawn pitch or parapet, if it gets there (only a drop, a fall or a jump does: the sides
are walls). The ground round it is the ground's heightfield, as everywhere, so the box's foot
should reach below the ground's lowest point under it, or the walker sees light under a building it
cannot enter. What a box hides is hidden from every reader: a cast passes through a declared
`None` and meets a box's face where the facade is set back from it, and a module's supports find
the box's top.

**What it costs**: a box shape is 12 triangles and its piece record; a `None` costs nothing. The
proxies a city's buildings would have cut — the landing's whole build, at about 600 k triangles a
second a thread — are not cut.

Five cases hold it (`tests/instance_collision_tests.cpp`, no device, the small facades of
`tests/support/facade_fixture.h` at 0.9, a box a metre proud of the face): **a box** stops a
walker at its front less its radius (the same facade by its mesh stops it at its sills, before
the box's front), and is one shape of twelve triangles with no proxy cut or built (`proxies`,
`proxy_triangles` and `proxy_cut_ns` zero, `box_shapes` 1, `box_triangles` 12); **a `None`** has
no piece and no compound, the walker goes through the wall, and with the builds ahead on two
workers nothing is handed over and the instance is counted skipped; **the builds ahead** over a
box, a `None` and a plain facade hand over the plain one's proxy alone and count two skipped;
**the default**: three facades with a table of declared bodies no instance names walk the same
1,200 states as with no table, with the same proxies; and **streamed**: the three as one entry's
placements carrying 1, 2 and 0 to their tile stop, pass and stop the walker as read whole, with
one box piece and one placement left out at the activation. `authored_tests.cpp` holds the
generator handing its set's number on every placement in every ring, and the renderer's
`authored_scene_tests.cpp` the reader: a streamed world's first oak declared a box is the set's one
numbered instance and the one placement of its tile carrying it, the whole read's instance and its
loaded table name it, and a scene file's `None`s share an entry, a `Mesh` is none declared, and a
box with a zero half extent refuses the read naming the instance.

Since W220, four more: **a present-day box** walks the 1,200 states it walked, pinned on the tree
before; **a box turned a quarter** about +y stops the walker at its turned front (1.5 m from the
facade, not 1 m), one shape of twelve triangles; **a body of two boxes** stops the walker at each
box's front and is one shape of 24 triangles and one piece; and **the fixture read as a file**
(`turned-boxes`): the turned block's face 5 m from its origin along its normal and its end 12 m
along its long axis, by `yaw_deg` and by `rotation` alike to a millimetre, and the L's inner corner
at its first wing's face. The renderer's `authored_scene_tests.cpp` holds the read (today's box no
turn and one box, a yaw and the same rotation one turn, `more_boxes` a run that the next body
follows, and the refusals) and `wind_places_tests.cpp` a body's two boxes as the field's two.

W270 adds: **a prop's turned box** (`far_forest_tests.cpp`), read
from a file: turned 90 it stops the walker at its turned front, on a prop itself turned 90 at the
front of the half turn the two make, and turned 30 its near face stands where a positive turn puts
it, which a turn the other way does not; the reader's refusals of `more_boxes` on a `None`, of a
rotation of 1.4e-7 (a first box, a further one, a prop's), and of a body one box past the table's
end, the body that just fits read; and a body of three boxes on a turned instance among other
bodies as the wind field's boxes, from the file's form and the loaded one.

## Doors

(2026-11-18, roadmap S91; [ADR-0070](../adr/0070-a-door-is-a-kinematic-box-held-by-the-walker.md);
plan [14 §14.4](../plan/14-structures.md#doors-the-first-kinematic-bodies).) **A door is the
scene's first body that moves**: a box on the kinematic layer the size of its leaf, about an upright
hinge (`DoorBody`: the hinge's foot, the closed heading and the swing in integer millidegrees, the
leaf's half sizes, the speed, the state and the angle reached). A host hands its doors with
`set_doors` and calls `step_doors(&walker)` on every tick after the ring's update and before the
walker's step; `toggle_door(key)` at a tick sends a door toward its other state; `door(key)` reads
it back, which is what a saved village keeps. **Made with its tile, let go with it**, in key order,
as a prop's body ([Props](#props)); its state is the world's and goes on while its tile is away.
**Its angle moves by an integer a tick** (`k_door_speed_mdeg` = 375, 90 degrees in a second at 240
Hz) and the box is put at the pose that integer names with `set_body_transform`, never driven by
`move_kinematic`, because this world is never stepped (ADR-0070 decisions 2 and 3). **The turn is
the same bits on every compiler** (`door_rotation`): the integer is reduced to a half turn either
way and the half angle's sine and cosine are core/math's deterministic ones (`det::sin`,
`det::cos`), never the C library's, which until 2026-11-18 made a walk through a door replay
differently on MSVC and glibc although the angle was the same; `scene_collision: a door's turn is
the same bits on every compiler` pins it over two turns at an eighth of a degree. **`set_doors`
keeps the numbers in range and one door a key**: a speed of 1 to 180 degrees a tick (none the
default), a swing within a whole turn either way, so the integer swing never overflows; the first
door given of a key is kept and a later one refused and counted (`DoorStats::refused`), so `door`
and `toggle_door` answer for one door. **A door whose leaf already stands in the walker** (a
restore, a drop or a teleport into its arc) moves away from it and holds only toward it: the test
is how far the leaf reaches into the capsule (`leaf_depth`, the radius and margin less the
distance, a correctly rounded square root), and from an angle that is in, the leaf goes while each
next angle reaches less far than the one before and holds the moment one would reach further, then
tests as below once it is clear (`DoorStats::clears` counts the ticks it moved so). Until
2026-11-18 the test was a yes or no, and since every angle near one that meets the walker meets it
too, such a door held whichever way it headed until the walker left (`scene_collision: a door
already in the walker moves away from it and holds toward it`, 7 ms). A walker standing on the
hinge line, whom no turn brings nearer or farther, holds the door both ways. **A door that
would enter the walker holds its angle**: the leaf at the next angle is tested against the capsule
— both upright, so the test is exact in the leaf's frame — and a door that would come within
`k_door_hold_margin_m` (5 cm, past the character's contact padding, so a leaf never presses the
walker into stepping aside for it to creep after) stays where it was that tick and counts a hold (`DoorStats::holds`). **The
arc is tested, not only its end**: a tick's travel is tried every degree (`k_door_sweep_mdeg`;
through a degree a leaf's edge 17 m from its hinge moves the walker's 0.3 m radius) and the leaf
goes as far as the last angle clear of the walker, so a door a game gives a quarter turn a tick is
held in the walker's path instead of passing through it, which until 2026-11-18 it did; at the
default speed the travel is one test at its end, as before (`scene_collision: a fast door is held
along its arc, never swung through the walker`, 6 ms). **Only the walker holds a door**: the walker's
world is never stepped, so two leaves, or a leaf and a prop, pass through each other, and a walker
squeezed between a held leaf and a wall is never pushed, so it can always walk out the way it
came; a leaf that stops at a prop or at another leaf is not built. The walker collides as `Moving`, so
its sweep meets the kinematic layer: a closed door is a wall, an open one a wall at its angle. A
cast that meets a leaf is `HitKind::door`, its `instance` the door's key. **What it costs**: a
scene with no doors pays an empty check a tick; a door costs a transform write on the ticks it
turns and nothing standing. **A swing is a move** (2026-11-18), as a prop's is ([What a moving
prop costs](#what-a-moving-prop-costs)): the box is put at its angle and its node in the kinematic
tree follows it, and the broadphase is rebuilt only at a step that made or let go a door's body.
Until then every tick a door swung rebuilt it over every body the world holds. `scene_collision: a
swinging door costs the walker's tick a move, not a rebuild` (0.2 s in `msvc-debug`) stands 30
doors and 300 static boxes round a standing walker, keeps k of them swinging, and times 300 ticks
of the ring's update, `step_doors` and the step; it asserts every swinging door moves every tick
and that no tick allocates. Medians of a tick in microseconds, `msvc-release`, two alternating runs
with the machine at 73 to 87 % CPU and other rows building, so upper bounds:

| doors swinging | before | after |
|---:|---:|---:|
| 0 of 30 | 2.9 / 4.8 | 4.9 / 2.8 |
| 1 of 30 | 57 / 68 | 5.5 / 3.2 |
| 30 of 30 | 69 / 80 | 18.7 / 18.7 |

Before, one door swinging cost the tick about 60 µs over 330 bodies, all of it the rebuild, and a
walk's broadphase also holds every held tile's ground and placements; after, a swinging door costs
about half a microsecond (30 against 0), the leaf test against the walker and the transform write.

Three cases in `tests/far_forest_tests.cpp` (no device): a closed door across a doorway stops a
walker at the leaf's face less its radius, toggled it swings open in exactly 240 ticks and the
walker goes through; a door closing on a walker in its arc holds short of it, counting holds, and
finishes once the walker steps away; and two worlds given the same toggles at the same ticks reach
the same angle, the tile let go takes the body and keeps the door, and the body is made again when
the tile comes back.

**The walker's interact and a module's door service** (ABI 13, 2026-11-18; [apps](apps.md#doors-a-module-answers-for)).
engine-view's walker calls `step_doors(&body)` on every step after the ring's update and before the
character moves, and before it its interact: `door_to_reach` finds the nearest door that turns
(a door that stands, `DoorBody::fixed`, is passed by) whose leaf's
middle stands within reach of the feet on the ground (1.5 m, and within 2.5 m up or down) and
within 60 degrees of the way the walker faces (a comparison of products, no angle), the smaller
key on a tie; a game module's `game_door` may refuse it, and a module's own `door_toggle` lands at
the same point of the next step. `scene_collision: an interact reaches the door in front of the
walker, none behind it` holds the choice, and `an interact passes a standing door by for a turning
one behind it` the skip: until 2026-11-20 the interact took a standing door 1.0 m away over a
turning one at 1.3 m and E did nothing. A module's `door_nearest` still finds the nearest hinge,
standing or not.

**Not built of S91**: a turned door's leaf on a streamed tile (below, "What is drawn swings with
what collides": until it is, a streamed tile's door stands, roadmap S117), leaves hung where a
house is drawn with none (S116), the state written back through the document (D37), and a closed
door as an area navigation opens.

### What a door costs

(2026-11-18, S91's second leg; `msvc-release`, five alternating pairs of the same two binaries —
before, this leg's parent's scene collision, after, this leg's — with the machine at 100 % CPU,
12 to 22 compilers of other rows running and 15 to 30 GB of commit free, so every number is an
upper bound; medians of the five medians in microseconds.) A difference is called real only when
it holds its sign in all five pairs.

| case | before | after | |
|---|---:|---:|---|
| a tick, 0 of 30 doors swinging | 10.9 | 11.3 | not shown (one pair the other way) |
| a tick, 1 of 30 swinging | 11.5 | 11.7 | not shown (two pairs equal) |
| a tick, 30 of 30 swinging | 24.9 | 26.2 | real: +0.3 to +1.7 in every pair |

The 30-door row's 1.2 µs, about 40 ns a swinging door, is what a declared door's frame costs every
test: its turn is the piece's times the door's (`base * door_rotation`, one quaternion product in
the pose and one in the walker's test), and the test is a depth with a square root rather than a
yes or no. It buys a door that turns with the building it hangs in and one that can leave a walker
it is already in. A first version that asked the depth at the angle a door stands at on every tick
cost 3.2 µs over the same 30 (+1.8 to +7.3 in every pair); it is asked now only when the first
angle tested is in, which a door swinging clear of the walker never is.

**A tile's load with its leaves** (`scene_collision: a tile's declared leaves cost its first step
their doors alone`, after only, since the case is new; the same machine): a wall placed once
whose mesh declares no leaf or 30, its tiles let go and taken again twenty times with the doors
forgotten between, so each return is a first sight.

| leaves on the tile | ring update (the tile's bodies) | first `step_doors` (the doors) |
|---:|---:|---:|
| 0 | 22.9 | 0.1 |
| 30 | 27.2 | 55.0 |

The ring update is not shown to differ (one pair of five the other way: the 30 records are copied
into the piece's proxy, nothing else); the first step after the tile came in is the doors' own,
about 1.8 µs a door — its box shape, its kinematic body and its share of the one broadphase
rebuild — paid once a tile's arrival, never on a standing tick (300 standing ticks with the 30
doors made allocate nothing). What stays is the 104 bytes a door ([What props and doors keep
resident](#a-props-proxy)), and before the first frame nothing.

**A door a building declares** (2026-11-18). The description says everything a door is — an
opening with a leaf, the jamb it hangs on and the side it opens to — and the way from it to the
scene is three pieces, none of them a rule of this module's. **(1)** The structure mesh generator
writes each leaf into its container as section 53 (`geometry::ClusterFileDoor`,
[geometry](geometry.md#doors)): shut, its pivot, the way it swings, its sizes and the angle the
description stands it at; the loaded mesh carries it (`renderer::SourceMesh::doors`), a cached
build and a fresh one alike. **(2)** The leaf is a mesh of its own (the structures' `leaf` scope,
[structures](structures.md#leaves-and-mullions)), so the house's proxy, cut from the house's mesh,
no longer holds it standing at the description's angle as a wall whatever the door did; the frame
is open in the proxy and the door is the only thing in it. **(3)** A proxy keeps its mesh's
records (`Proxy::doors`, with the scale it was cut at), and **on a ring change `step_doors` takes
in every held tile's declared doors** (`take_declared_doors`): each record of each piece a door
(`declared_door`), its hinge the pivot placed by the piece, its turn the piece's turn times the
shut leaf's heading — made from the record's direction by the half-angle identities, square roots
alone, never an arc tangent — its swing the side the record opens to (`open_mdeg` ±90°, its
thickness `face_z` behind its face on the other side), standing at the record's angle and open
when that is not shut. **Its key is its place** (`declared_door_key`): the piece's name
(`support_placement` — a scene instance's index, a streamed placement's entry and id, or its tile
and place among the tile's placements) and the leaf's index, top bit set so it never meets a host's
key below 2^63; never the order tiles came in. **A scene's piece and a streamed piece are never one
name** (2026-11-21): the value alone tells the three forms apart — an index below 2^32, an entry
and id under bit 62 (`k_placement_streamed_tag`), a hash under bit 63 — because the key is made of
the value and nothing else. Until then a streamed piece with an id was `entry << 32 | id`, so entry
0's piece n was scene instance n, and the streamed cot beside a scene's hung house at instance 1 took
the house's door by key: a ring change made it again as the cot declares it, shut and standing
(`scene_collision: a streamed piece never takes the door of the scene's instance`). An entry at
`k_placement_entry_limit` (2^30) or past it would reach the tag, so it takes the hashed form.
Nothing engine-view saves holds a key, and `k_walk_version` did not move for it (3 then): only a
streamed piece's name moved, and its doors stand, so a module that kept one of their keys (`DoorState::key`) lost no
state, only a name to ask by again. **The top bit is the host's to keep, not checked**:
`set_doors` takes a key with it as a declared door handed back (a restore of `doors()`), counts it
declared and lets it win over the declaration, so a host that named its own door with the top bit
set could hide a building's; it cannot be refused there without refusing every restore. A key already held is not taken again, so **a
restore wins** (a `set_doors` of the doors a save read back keeps their states, declared or not,
except whether a declared one stands, below),
and **a door outlives its tile**: let go, its body goes and its state stays and goes on turning;
back, it is made where it stands. The doors found are sorted and merged by key, so the tiles'
table order and the order they came in reach nothing. **What collides is what is drawn**
(2026-11-20): a piece's records are doors only where the renderer hung its leaves
(`PieceRecord::leaves`) — a scene instance the scene hung them on (`SceneData::leaves`' houses),
or a tile's own mesh whose recipe's generator answers `leaves`
(`renderer::placement_mesh_hangs_leaves`, the rule `hang_placement_leaves` hangs by). Everywhere
else the house is drawn with an empty doorway, and the doorway stands open and walkable: **a mesh
the scene fits** (`SceneMeshInfo::fit`, whose records are in the unfitted frame), **a house in a
streamed world's authored run**, **a house a streamed generator places as a resident mesh** (the
tile hangs leaves for its own meshes only), **any `.clusters` file**, built from a recipe or
imported, whose path names no generator, and **`engine-view --mesh x.structure.json`**, which reads
no scene and so hangs nothing. Until 2026-11-20 each of these made a door from section 53 alone,
an invisible box in an empty doorway that stopped the walker and opened with E (`scene_collision: a
declared leaf the scene hung no instance for makes no door`). Hanging leaves on those paths is
roadmap S116. **A streamed tile's door stands** (`DoorBody::fixed`, 2026-11-20): its leaf is drawn
at the declared angle in the tile's block, which nothing turns yet, so its box stays at that angle
and collides as drawn — a leaf drawn shut still stops the walker, one drawn open leaves the way
through — `toggle_door` refuses it, the walker's interact passes it by without asking a game, and
a module's `door_toggle` answers `Unsupported` (its `door_nearest` and `door_state` still find
it). Having no state of its own, it **goes with its tile** and is made again as declared when the
tile comes back, so the doors a streamed walk keeps are bounded by the ring; a door that turns (a
scene's, or a host's) still outlives its tile, its state the world's, bounded by the scene's
leaves. Until then a toggle swung the box and left the drawn leaf where it was: a gap the picture
showed shut, or a box across a doorway it showed open (`scene_collision: a streamed house's doors
stand as drawn, and a toggle turns none`). The turn drawn on a streamed tile is roadmap S117.
**Whether a declared door stands is the scene's, not a restore's** (2026-11-20): at a ring change
a held declared door takes `fixed` from the held piece that declares it, so one handed back
turning where its piece stands it is made again as declared (its angle the record's, its body put
there), and one handed back standing where its piece turns it turns again from the angle it was
handed; until then a restore was trusted, and a save edited or taken before streamed doors stood
turned a box its drawn leaf did not follow (`scene_collision: a streamed door restored as turning
stands again as drawn`, `a scene's door restored as standing turns again once its piece is held`).
**A door a leaf, not a house** (2026-11-20): a scene's house makes a door of a record only where
the scene hung that record's own leaf (`SceneLeaf::leaf`, kept sorted by house and leaf), so a
load that kept one leaf's instance and dropped its neighbour's makes the one door; until then any
leaf hung made a door of every record (`scene_collision: a house's leaf the scene did not hang
makes no door beside one it did`). **Nor through a restore** (2026-11-21): at a ring change a held
door of a declared leaf the scene does not make — its piece hangs no leaves, or its own leaf was
not hung — is dropped with its body, so a save from a build that made a door of every record,
handed to `set_doors`, leaves no box in a doorway drawn empty; until then both were kept as
handed, turning, and E opened them (`scene_collision: a restored door for a leaf the scene did not
hang is dropped`). **Today a door keys on a generator, short of the engine's
rule**: a container's section 53 is read and kept whatever wrote it, the structure generator or
an imported asset's writer, and a proxy carries its records; but it makes a door only where its
leaf is hung, and a leaf is hung today only where the mesh's path names a generator answering
`leaves`. So an imported asset whose container declares section 53 gets no door and an empty
doorway. The engine's rule is that a feature keys on a property any asset can declare, never on
what generated it; roadmap S116 closes this, hanging a leaf, and so making a door, from the
container's own section 53 for any asset on every load path. A mesh that declares no leaf costs
the ring change one test of an empty list a piece. `scene_collision: a placed piece's
declared leaf is a door, kept while its tile is away` (0.54 s in `msvc-debug`) stands a wall mesh
declaring one leaf and hands no door: the door is made, a wall shut and a way through open,
toggled while its tile is away it closes there and comes back where it was left, still one door,
and a restore of its key wins; `a declared door turns with its piece and opens toward its swing`
holds the hinge, the shut and open headings and the thickness's side under a quarter turn, both
swings.

**What is drawn swings with what collides** (2026-11-18). A leaf is drawn as an instance of its
own mesh whose transform the tick sets, the props' path: the structures capability meshes each
leaf alone in the door's own frame (the `leaf` scope: the hinge's foot at the origin, shut along
+x, its thickness on the `face_z` side), so the instance's transform is `door_leaf_pose(door)` —
the hinge and the door's whole turn, nothing else — and the box the walker meets is the same pose
moved half the leaf along, up and through. `scene_collision: a building's leaf mesh stands in its
door's box at every angle` (`tests/structure_walk_tests.cpp`, 4 ms) meshes each of the example
cot's five leaves, places its door off the origin under a turn of the house, and holds every vertex
of the leaf moved by the pose inside the box at five angles of its swing (the proud board's 3 mm
through the thickness allowed).

**The leaf is drawn where its door is** (2026-11-18, S91's third leg). A mesh generator may answer
`leaves` (`assets::MeshGeneratorDesc::leaves`, `assets::GeneratedLeaf`): for a file's bytes, each
leaf its mesh leaves out — the record its container's section 53 holds, and the leaf's own mesh as
a path beside the file's and a recipe (the structures capability answers with `leaf_path` and
`leaf_recipe`, the whole and the exterior scopes only, as section 53 is written). The renderer
hangs them, naming no generator: **a scene** (`renderer::hang_scene_leaves`, the last thing
`read_scene_file` does before the terrain's mesh) gives every instance of such a mesh one instance
of each leaf's mesh after every other instance, so the instances before keep their places and the
collision's keys (a scene instance's index) do not move; and **a streamed tile**
(`renderer::hang_placement_leaves`, in the placements consumer's `generate`, never for a query)
appends each leaf's mesh to the meshes it hands and a placement of it after its own. **A hung leaf
leaves no footprint** for the entries after it (2026-11-20): the whole read hangs its leaves after
every entry and the query tile hangs none, so until then a drawn tile alone handed a later entry a
disc round each hinge (about 1.9 m for a door), and a forest after a village stood differently
round its doors in a streamed tile than in the whole read (`scene_collision: an entry after the
houses is handed no footprint for their leaves` asks a probe entry after the example cot in the
drawn tile, the query tile, the collision's tile and the whole read, and holds the same footprints
and the same open points in all four). A leaf's mesh reaches `sqrt(w² + h² + t²)` about its hinge,
the box's far corner at any angle, where it said the larger of its width and height. Each stands at
its record's declared angle by the functions the collision's door is made by
(`renderer::hinge_turn`, `leaf_heading`, `leaf_side`, `leaf_declared_mdeg`; the collision's
`door_rotation` and `declared_door` call them), so **a house nobody has touched draws what it drew
when the leaf was in its mesh**: `scene_collision: a house's leaves are drawn where its doors stand,
shut as it drew them` (`tests/structure_walk_tests.cpp`) hangs the example cot's five leaves turned
45 degrees and off the origin, as a scene's instance and as a tile's placement, and holds every
vertex of each drawn leaf within 0.1 mm of the door's box pose and of the leaf the house's mesh held
— the old mesher's frame rebuilt from the record (its pivot, its run `cos a shut + sin a swing`, its
thickness `sin a shut - cos a swing`) — and the tile's within 10 µm of the scene's. Two houses of
one description draw one leaf mesh each leaf (the leaf's path names its recipe). **The collision
leaves a drawn leaf out** (`SceneData::leaves`): its door's box is what a walker meets, and a leaf's
instance binned as a static piece would wall the doorway shut whatever the door did.

**On the ticks a door turns, and on no others, its leaf is written** (engine-view's walker,
`Walker::leaf_moves`, `flush_leaves`): the walker counts the doors `step_doors` moved, and a flush
after a step that moved none reads nothing; after one that did, each loaded leaf whose door's angle
is not the one it is drawn at is placed at `door_leaf_pose` and handed between frames in one
`SceneRenderer::move_instances`, the actors' path, from scratch sized when the walker starts, so a
standing door allocates nothing and writes nothing to the GPU. `walk: the interact opens the door in
front, its leaf drawn as it turns, and a no holds it` (apps/engine_view, no device) walks at a
declared door through the session and its input log, presses E against it, and holds 240 writes of
the leaf on the 240 ticks it turns and none after, the last at the door's hinge a quarter turn
round, the walker through; with a game's door service answering no the door stays shut, nothing is
written and the walker stops at the leaf. A scene with no leaf costs the read one null test a mesh
and the walker one comparison a flush. **Not built**: a door on a **streamed tile** does not turn
— its leaf stands at the declared angle in the tile's block, and so does its door
(`DoorBody::fixed`, above; writing the turn through `renderer::DynamicBlock::changed` is roadmap
S117) — and a house in a streamed world's authored run hangs no leaf (its leaves would outstay it
in the prefix), nor does a mesh the scene fits (`SceneMeshInfo::fit`), since its records are in the
unfitted frame: neither makes a door (roadmap S116).

## Holes

(2026-11-07, roadmap W87; [terrain](terrain.md#holes).) A terrain's `holes` take the ground away under them, as the drawn ground's meshes leave their cells out. On the collision lattice a sample is **no sample** — the backend's no-collision height, `physics::k_heightfield_hole`, Jolt's `cNoCollisionValue` — where all four cells round it are holes by the terrain's cell rule, so the triangles that use it have no collision and the opening the walker falls through lies inside the one drawn (at the drawn levels' finer spacing the same rule takes the rim cells closer to the outline). `ground_height` answers none over a cell any of whose corners is no sample. A walker that steps in falls to whatever stands below — a cave passage's floor, a body like any placement's (the passage is a mesh, and its proxy is cut from its DAG, [caves](caves.md)). Only a tile whose window a hole's bounds reach pays: one bounds test a hole a tile, and then a copy of its heights with the hole samples set (`SceneCollision::holes_reach`, `hole_sample`). `tests/terrain_hole_tests.cpp` holds it: a 6 m round hole over flat ground with a floor 4 m below — no ground at the centre or 1.9 m out, the ground 4.5 m out, a ray straight down meeting the floor through the hole and the ground beside it, and a walker 6 m west walking east falls in and stands on the floor at −4 m.

## Spaces under the ground

(2026-12-22, roadmap W323; [terrain](terrain.md#spaces-under-the-ground).) A walker on a platform twelve metres under a street has the street's heightfield over its head, and `follow` read that as sand that had risen past its feet: over a terrain that moves, it lifted the walker through the ceiling onto the street. The ground is therefore asked in **two forms**. `ground_height(at, out)` is the **column's**: the heightfield at (x, z) whatever the height asked from, which is what its callers that hold no height want (a game's ground, the ears' shelter, and the tests that ask at y = 0), and it is unchanged. `ground_under(at, out)` is the **point's**: the same number, and none where `at` is inside a space the scene declares. `follow` asks the point form from the walker's feet for the ground it carries by and for the ground it lifts onto, so inside a space it neither carries nor lifts, and what holds the walker is the room's own collision. The heightfield's body stays whole over a space, as over a cave: a capsule meets it only by a room whose air reaches it. A scene with no space asks one empty set after the tile was found.

`tests/terrain_space_tests.cpp`, "no ground under a point in a declared space, and a walker there is not lifted": a floor 4 m under a flat ground that rises a metre, walked with the space declared (the feet stay on the floor) and without it (the same walker is lifted onto the ground, which is what the case would miss if it proved nothing).

## Channels cut into the ground

(2026-11-07, roadmap W89; [tileset](tileset.md#channels-cut-into-the-ground).) A channel's cut is written into an authored ground's heights when its set is built, so the collision, which reads the set's source, stands on the cut ground with **no change of its own**: the heightfields hold the bed and the banks' faces, and `ground_height` inside the cut answers the bed. `tests/channel_cut_tests.cpp` (where the tile-set capability is linked) holds it: a channel 4 m wide and 0.8 m deep with banks at a rise of 0.5 over flat ground 2 m up answers 1.2 m on its line, 1.5 m a metre either side, 2 m at the top of the bank and past it, the set's heights to the bit on the collision's lattice, and a character walked across it goes down to the bed and up onto the far floodplain.

**Raised ground the same way** (2026-11-10, roadmap W98; [tileset](tileset.md#ground-edits-that-raise-as-well-as-lower)): an edit that fills — a causeway, a berm, a pad, a deposit's surface — is written into the same heights, so the collision stands on it with no change of its own either. `tests/channel_cut_tests.cpp`, "the ground on a fill is its crest, and a walker stands on it": a causeway 4 m across its crest and 1.5 m over flat ground 2 m up answers 3.5 m on its crest, 2.563 m two metres past it (down its face at one on two and rounded into the ground), 2.167 m six metres out and the ground at ten, the set's heights to the bit, and a character set down over the crest stands on it (0.7 s in `msvc-debug`).

## The entries before this one

(2026-11-11, roadmap T114; [scene_gen](scene_gen.md#the-shapes-a-tile-occupies).) A streamed scene's entries are asked for a tile in the scene's order, and each is handed what the ones before it put there: **their placements' discs and then the shapes they said they occupy** in `Context::earlier`, and **those shapes in the tile's exclusion**, a copy of the scene's made the first time an entry of the tile hands one. That is `world::PlacementTiles::build`'s rule for the drawn tile, followed here word for word in `gather_placements`, so the collision's tile is the drawn tile: a disc at the placement's millimetre, its mesh's reach on the ground (`renderer::ground_radius`, measured once a mesh a gather, or the tile's own word for a mesh it handed) times its larger ground scale. Until T114 `context_for` handed no `earlier` and `gather_placements` no shape, so an entry that kept off a tread, a mouth's apron or a tree's disc on the drawn tile made bodies on them here — posts nobody could see, standing on the path. The lists are the gather's own (a build ahead gathers on a worker), and a polygon's points are copied into them (`scene_gen::FootprintList`), since the scratch the entry wrote them into is the next entry's by then. One thing still differs from the drawn build: the drawn tile hands a generator `Context::stand`, the ground under a time-lapse as it stood at the tile's build, and the collision hands none.

`tests/scene_collision_tests.cpp`, "a later entry keeps off a tread's band as on the drawn tile": a tread entry hands a band 1.5 m either side of z = 16 m and stands one post, and a probe entry stands a post on every point of a 2 m lattice nothing earlier covers; the collision's probes on tile (0, 0) are the drawn tile's, point for point (239, the band's row of 16 and the post's point left out), nothing is under the band's line, and a walker going east along it walks its 15 m unstopped (0.4 s in `msvc-debug`). Run against the gather before T114 the collision's probes are not the drawn tile's, straight down on the band's line meets a probe's top 1.5 m up, and the walker stops at x 1.38, against the first probe on the band.

## Seeing the collision

(2026-11-08, roadmap P62; `include/systems/scene_collision/collision_draw.h`.) An invisible wall is named by looking at it: `CollisionDraw` is a frame pass registered at the renderer's registration point ([renderer](renderer.md#frame-passes), `SceneRenderer::add_frame_pass`) that draws, over the shaded picture, every held tile's **proxy triangles as wireframe** — one colour a tile's compound, the hue from the tile's coordinates, the walker's own tile at full brightness — the **ground's heightfield lattice** as lines in teal (bright under the walker), so the ground's collision is seen against the drawn ground, and the walker's **capsule** in yellow. engine-view's `--collision-draw` ([apps](apps.md)) is its host.

- **Depth-tested against the frame's own depth.** The pass is one compute shader (`shaders/collision_lines.slang`), a thread a line and a view: the segment is clipped to the near side in clip space, projected, clipped to the view's rectangle and walked a pixel at a time, and a pixel is written into the linear colour image where the line's reversed-Z depth is at least the visibility buffer's there less 1% of it (`DrawOptions::depth_tolerance`), so a line on the surface it outlines shows through that surface's own depth and a line behind a hill or a trunk does not. A compute walk rather than a line pipeline because the frame's depth is the visibility buffer, a buffer the frame-pass context hands over, not a depth attachment; a resampled (Panini) view is skipped, since its region of the buffer is not its picture.
- **Made on the CPU each frame it is on, in the frame's space.** The lines are built at record time from the consumer's held tiles (`held_tile`, `held_piece`), in metres from the frame's eye with the difference taken in f64 (ADR-0053), and copied into a host-visible buffer a frame slot, grown to the next power of two and never shrunk, so a steady frame makes no buffer. A tile's pieces are kept only when the consumer was made with `Config::keep_shapes`, which keeps each proxy's triangles and each held tile's pieces on the CPU beside the backend's shapes and changes no body.
- **A tile draws what stands in it** (W272): of each piece, the triangles whose centre stands in the tile's square, so a piece reaching past its tile — a building across an edge, a mesh a kilometre across — is drawn once, a part by each tile, rather than whole by every tile it reaches (a piece whose bounds stand in its tile is drawn whole without a look at a triangle; `DrawStats::outside_lines` counts what a tile looked at and left to another). Before W272 a tile drew its pieces whole, so a mesh a kilometre across was drawn by every tile it reached and one such tile passed the budget ([A mesh a kilometre across](#a-mesh-a-kilometre-across)).
- **A budget of lines a frame** (`DrawOptions::max_lines`, 1,048,576, 32 MB a frame slot at most): the tiles within the radius are taken nearest first, whole, and the first that would pass the budget is dropped with every farther one — **except the nearest, which always draws** (W272): its lattice if it fits, then its pieces in order while each fits, the first that would pass left with every one after it (`DrawStats::tiles_partial`, `pieces_dropped`). `DrawStats` counts what was drawn and dropped and the draw logs when the dropped count changes.
- **Whose collision.** The draw keeps a consumer of its own (`CollisionView`): a physics world, one ring round a point with no budget, the walk's numbers — the same bodies a walker standing there meets, since a consumer's tiles are a function of the scene and those numbers. engine-view stands it at the walker's feet when walking and at the frame's eye in flight, so a camera path can look at a mark. Its ground is the ground provider seen as tiles, which is the authored set's own heights to the bit ([The ground moves](#the-ground-moves)).
- **Off, nothing exists**: no consumer, no pass, no buffer, and the frame is the bytes it was (frame_pass.h's contract; `tests/collision_draw_tests.cpp` captures it before, with and after).

`tests/collision_draw_tests.cpp` holds it: the lines are three a held proxy triangle plus the lattices' 2 n (n − 1) a tile and the capsule's; with room for five of nine tiles the four corner tiles, the farthest, are the ones dropped; `tests/kilometre_mesh_tests.cpp` that a mesh a kilometre across is drawn by all nine tiles within a budget its whole proxy a tile passed, the same lines bit for bit whether a tile holds it cut or whole, and that the nearest tile a line short of its own count draws its pieces in order and drops the rest; and on a device a box over the hills colours over a hundred pixels inside its projected outline and none outside it, and with the pass removed the frame is the bytes it was before. That device opens through the test profile (W295, 2026-12-06; `gfx::test_device_overrides()`), so under `ENGINE_GFX_TEST_DEVICE=titanxp` the case draws on a device with no mesh shaders and no ray queries, and passed by hand on 2026-12-06; it holds its device to lack every row the profile removes, which asserts something only where the profile is set, and the merge's weaker-card leg does not run `scene_collision.gpu` yet (T317). Before, it opened `gfx::DeviceOptions{}` and drew on the card as it is whatever the variable said.
## Invariants

Each is a test in `tests/scene_collision_tests.cpp` (no device, no generator capability: a ground provider and a placement generator of the test's own, meshes whose DAGs the geometry module builds) unless it says otherwise.

- The ground is a heightfield a tile on the provider's lattice: 9 tiles, 9 bodies and 9 × 34 × 34 samples round a walker at a tile's centre; straight down onto the collision the provider's height to 0.5 mm on the lattice (the backend's quantization), and `ground_height` the backend's triangulation to 0.3 mm between.
- Bodies come and go with the ring within its budget: two tiles an update from a first fill, the walker's own among them; walking 2 km east and back with a post on every tile never more than 9 tiles and 18 bodies held, the physics world's body count always the consumer's, every body made either live or let go, and the walker's ground always the provider's; then 1,200 updates a whole tile apart with no budget, 7,846 bodies made in all through a world of 256, and no failure.
- A scene read whole collides as its instances: one proxy a mesh however many instances, a wall's top 3 m up where its box's is, a piece across a tile edge counted in both tiles, and a character walking at the wall stopped at its face less its radius and padding.
- Dense sward has no proxy: all 4,800 triangles of 400 parentless flagless blades, including zero, are excluded; the paired flagged trunk retains 12 triangles and stops the same walker. The POC route A/B remains for its session to resume; this synthetic regression establishes the engine rule, not the cause of that route symptom.
- The far forest never collides: a far tile's star over a trunk, binned, stops a walker 1.5 m out; named in `SceneData::far_forest` it is left out and the trunk stops the walker at its face less its radius (`tests/far_forest_tests.cpp`).
- The collision draw's lines are the held proxies' edges and the lattices', its budget drops the farthest tile first, and its pass draws where the proxy is and nowhere else; off, the frame is the bytes it was (`tests/collision_draw_tests.cpp`, [Seeing the collision](#seeing-the-collision)). A tile draws the triangles that stand in it, and the nearest tile always draws (`tests/kilometre_mesh_tests.cpp`).
- A mesh reaching more tiles than a ring holds is cut to each tile at the tile's build: a tile holds exactly the whole proxy's triangles that reach it or its skirt, the same floats in the same order, the whole proxy is never built, the cuts go with their tiles, and a walk over it is the walk over the whole within a millimetre ([A mesh a kilometre across](#a-mesh-a-kilometre-across)); a tile's cut reads the clusters a tree over the mesh's copy hands it, a few for each that reaches the tile, and keeps W272's cut word for word ([A tile's cut reads its share](#a-tiles-cut-reads-its-share)).
- A tree collides by its wood: a frond's triangles leave its proxy, a walker passes through the frond and is stopped by the trunk ([What gets no body](#owned-data)).
- The understory collides by a shrub's stout stems alone: a walker passes a frond (a part of no wood) and a 9 mm stem (no flag), 24 triangles leaving the proxy, and is stopped by a 22 mm stem flagged a collider at its face less its radius (`scene_collision: a walker passes a fern, a tuft and a thin stem and stops at a hazel's`).
- A vine's or a cover's companion gets no body: a slab across the path all on part 1 under an empty part 0 keeps no proxy triangle, its twelve left out, and straight down where it stands meets the floor (`scene_collision: a vine's or a cover's companion gets no body at all`).
- A proxy is the coarsest cut within the error: at 0 the leaves (8,192 triangles of a ball), at 5 cm 510, whose surface stands within 5 cm of the leaves' along eight rays.
- A proxy cut from the collision's own copy, after the scene's floats are released, is the old cut of the floats word for word, and a walker is stopped by it; a cut asked under the copy's floor cuts the floor and is counted ([The collision's own copy](#the-collisions-own-copy)).
- A streamed scene's **prefix** collides as its instances too (W88, 2026-11-07): what the load keeps out of the streamed sources — an actor, a deformed instance, a mesh whose reach passes a tile (`kept_reach`, so a 50 m cliff slab) — stays in `scene.instances`, and `create` bins those by the tiles their bounds reach whether or not the scene streams; a tile's compound then holds the streamed entries' placements and the bin's instances together. The binning was bound to "a scene read whole" because the streamed case was written when the prefix held nothing a walker could meet; the owner walked through the cliff. Skinned instances, the terrain mesh and water still have no static body.
- A streamed scene collides as each generator's tile, asked in the inner ring's representation; a generator the executable does not carry is refused with the registry's sentence; a streamed placement far out collides where its generator put it ([Far from the origin](#far-from-the-origin)).
- Handed a tile source of the test's own — a plane the provider does not make — the ground held is that source's, at every point asked, and not the provider's.
- A moving ground stays within `ground_error_m` of the drawn one after every refresh, and the walker's tile within `k_underfoot_error_m`, under a travelling ripple; a still ground is never refreshed.
- A walker goes with a ground rising and falling at the renderer's per-frame bound, is never under the collision ground after a refresh, and a jump the rising ground catches is lifted onto it; on still ground `follow` is `refresh` (above).
- On the erg in time-lapse and at the game's own rate, standing at the owner's start at 600, and on rising sand at every rung of the dune ladder (`tests/time_lapse_tests.cpp`, where the terrain capability is): above.
- At 419 km, 10,000 km and 1e8 m the ground held is the origin's to the bit on and between the lattice points, the backend's field is the origin's, and a walk across a tile's edge is the origin's to a millimetre ([Far from the origin](#far-from-the-origin)).
- The ground built ahead of the ring changes no body: a 239 m walk across 30 tiles with the builds ahead and without has the same 4,800 character states; a tile the ring activates while its build is pending costs that tile's build at most ([The ground built ahead of the ring](#the-ground-built-ahead-of-the-ring)).
- The placements built ahead change no body: the same walk over 24 slabs a tile at four scales, stepped onto all the way, has the same 4,800 states with the generators' tiles, the proxies and the compounds built on a worker; and a tile left before activation leaks no shape — the physics world's table holds the held tiles' shapes and nothing else, and alive outside it are the cached proxies and the pending builds' compounds, none once the consumer is gone ([The placements built ahead](#the-placements-built-ahead)).
- An instance declared a box is one shape of twelve triangles and stops a walker at its face, its mesh never cut; declared `None` it has no body and nothing is built ahead for it; streamed, its placement carries the same to its tile (`tests/instance_collision_tests.cpp`, [How an instance collides](#how-an-instance-collides)).
- The tunables' defaults are the documented ones; the consumer's ring is one ring of the radius, with the budget.

## Public API

`include/systems/scene_collision/scene_collision.h`: `k_determinism`; the tunables' readers `spacing_tunable`, `radius_tunable`, `max_tiles_tunable`, `mesh_error_tunable`, `ground_error_tunable`, `max_refreshes_tunable`, `prefetch_tunable`, and since T166 `prefetch_workers_tunable`, `lead_tunable`, `mesh_copies_tunable` and `k_lead_max_tiles`; `SceneCollision::ring_ready` ([The walker held, not the frame](#the-walker-held-not-the-frame)); `k_underfoot_error_m`; `Config` and `config_from_tunables`; `ring_params_from_tunables`; `GroundTime`; `Stats` (with `carries`, `max_carry_m`, `lifts` — past a tenth of a millimetre, below which it is a step's gravity settling — and `max_lift_m`; the builds ahead's `prefetch_*`, `placements_ahead`, `ahead_ground_ns` and `ahead_placement_ns`, and the kept copies' `mesh_copy_hits`, `mesh_copy_reads` and `mesh_copy_bytes`; since W200 `proxy_cut_ns` and `proxy_shape_ns`, and the proxies built ahead's `proxy_ahead_submitted`, `proxy_ahead_built`, `proxy_ahead_waits`, `proxy_ahead_wait_ns`, `max_proxy_ahead_wait_ns` and `proxy_ahead_claimed`, with `Config::proxy_ahead_m`, `proxy_ahead_tunable` and `proxies_ahead_pending`; since W206 `proxy_ahead_declared`, `none_instances`, `box_shapes`, `box_triangles`, `box_pieces` and `none_placements`; since W272 `clipped_instances`, `clip_proxies`, `clip_triangles` and `clip_builds`, with `Config::clip_tiles`, `k_clip_tiles` and `k_clip_skirt_m`, and `HeldPiece::lo` and `hi`; since W289 `clip_clusters_read`, `clip_clusters_selected`, `cluster_trees` and `cluster_tree_bytes`); and `SceneCollision` — `create` (with the tile source its ground comes from, when not the provider's, and the job system the ground is built ahead on), `consumer`, `set_ground_time`, `prefetch` (before the ring's update), `refresh` (at a `WorldPos`, with the walker's `reach`), `follow`, `ground_height` (under a `WorldPos`), `stats`, `streamed`, and what is held for a debug draw — `held_tiles`, `held_tile` (`HeldTile`: the corner, the lattice and its heights), `held_piece` (`HeldPiece`: the mesh, its instance or entry, its place and the proxy's triangles and parts, with `Config::keep_shapes`) and `lattice_hole`. `proxy_source.h`: `ProxySource` (`build`, `add`, `mesh`, `clusters`, `emptied`, `points`, `sources`, `triangles`, `parts`, `bytes`, `counts`) and `k_copy_scale_headroom`, the collision's own copy `create` takes as `proxies` ([The collision's own copy](#the-collisions-own-copy)), and since W289 `ClusterTree` (`build`, over a copy's mesh or over clusters as given, `query`, `bytes`, `nodes`, `Node`, `k_leaf`), the tree over a cut mesh's copied clusters ([A tile's cut reads its share](#a-tiles-cut-reads-its-share)); `Stats::proxies_coarsened`. `collision_draw.h`: `DrawLine`, `DrawCapsule`, `DrawOptions`, `DrawStats` (since W272 with `tiles_partial`, `pieces_dropped` and `outside_lines`), `body_color`, `collision_lines` (the lines on the CPU), `CollisionView` (a consumer of its own round a point) and `CollisionDraw` (the frame pass: `create`, `set`, `follow_eye`, `set_capsule`, `destroy`). Positions are `WorldPos` ([Far from the origin](#far-from-the-origin)); the walker is a `physics::CharacterBody`, whose feet are too.

## Depends on

`base`, `containers`, `math`, `hash`, `jobs` (the ground built ahead), `log`, `time`, `tunables`, `schemas` (a streamed scene's `engine.scene.WorldRings`), `geometry` (the DAG a proxy is cut from), `gfx` (the scene's instances as uploaded), `scene_gen` (the ground's interface and the generators' registry), `renderer` (the scene as loaded), `physics`, `world` (the ring and its consumer table) and `sim` (the observer set). `engine_capability_requires(scene_collision physics world)`: with either off — the minimal build, or `ENGINE_WITH_PHYSICS=OFF` — this is off too, and engine-view's walker follows the ground instead ([apps](apps.md#walking)).

## What a module can ask

**The collision is what a game module's casts and supports read** (roadmap A43; hotload ABI 10, [apps](apps.md#what-a-module-can-ask-the-world)). A cast is the physics world's own ray or sphere against the static bodies this consumer holds; the consumer's part is to say **what it met** and **where a small animal can stand**, from the tiles it holds.

- **What a cast met** (`describe_hit(body, child)`): the held tile whose ground or placements the body is, and for a tile's compound the piece the hit's `child` is — `physics::RayHit::child`, the compound's child in the order it was built with ([physics](physics.md#which-piece-a-cast-hit)). That order is the tile's piece records', so **every tile keeps its pieces' records now** (`Tile::pieces_held`: mesh, instance, entry, offset, rotation, proxy — 48 bytes a piece), where until A43 they were kept only with `Config::keep_shapes` for the debug draw; `held_tile`'s `pieces` still reads 0 without `keep_shapes`. `covers(at)` and `covers_segment(a, b)` say whether held tiles cover a point and a segment's (x, z) (sampled every eighth of a tile, with the tiles that may alone keep a cut triangle there), which is how a cast's answer says whether a miss means a clear path.
- **What it sees** is what stops a walker, with nothing added: the ground's heightfield and each placement's proxy, a tree by its wood (above, "What gets no body"). A crown's leaves and twigs have no body and a cast passes them; a trunk and the parts the structural table marks load-bearing or a collider stop it. What lies outside the held tiles is not seen at all.

**Supports** (`supports_near(at, radius, min_size, out)`): the places within `radius` of a point, over the held tiles' pieces, at least `min_size` large, the nearest `out.size()` of them, nearest first — ties in the tiles' order (sorted by key) and each tile's piece order, so the answer is a function of the held tiles and not of the order they came in — with `found` counting every one and `covered` whether the disc's bounding square lay over held tiles. **What the two numbers mean** (A45): `radius` is a distance in three dimensions from the point asked to the support's own point on the surface, so a limb 10 m up is not near a point on the ground under it, and a piece is looked at only when its bounding sphere comes within `radius` of the point; `min_size` is compared with `size_m`, which is **a width a foot spans** for every kind — a perch's declared size, a limb's diameter at the point, a top's bounds' smaller width across (until A45 a top's was half that, so `min_size` asked twice as much of a top). A piece's supports come from **one** of three sources, the first it has:

1. **The perches its mesh declares** — `renderer::SourceMesh::perches`, the container's section 43 or a glTF's nodes ([geometry](geometry.md#perches), [assets](assets.md#perches)) — at the piece's place, rotation and scale: the point, its `up` (turned as a normal is under a non-uniform scale) and the declared size times the scale's smallest axis.
2. **The parts of its structural table** (a generated tree's section 37 with the motion parts of 35): every part with a radius whose axis, turned into the world, lies within 60° of level — so the trunk and the risers are left out — at the point of the axis nearest the asker, moved onto the axis's top by the radius there (the world's up less its share along the axis), the diameter the size and the part's id the `part`. Load-bearing or not: the table's flag is for what may hang from a part, and a bird perches on a branch a walker could not stand on. Where the tip is thinner than `min_size`, the point is moved toward the base to where it is not.
3. **The top of its proxy's bounds**: a ray straight down the bounds' top centre from a quarter metre above, onto this piece itself (the tile's compound body and this child, or no support), kept where the surface there is within 40° of level (the walker's slope limit, `WalkParams::max_slope_deg`), the smaller horizontal width the size.

**Which way a limb runs, and which piece it is** (A45, hotload ABI 12). A limb's support carries `along`, the part's axis turned into the world, unit, from its base toward its tip, so a bird can sit along the branch or across it; a perch and a top carry zero (any way round). Every support carries `placement`, the piece's name among every piece of the world (`support_placement`): a scene instance's index; a streamed placement's entry with the name its generator gives it (`Placement::id`, the `authored` entry's place in the scene file), bit 62 set so it is never a scene instance's index (["Doors"](#doors)); else its entry, its tile and its place among the entry's placements on that tile, hashed, with the top bit set — the same whenever and in whatever order the tile comes in, because a generator's tile is a function of the tile. Until then a streamed placement's support named only its entry, so every tree of one entry gave one name to its limbs of the same part and every rock of it one name to its top, and a module's reservation book took one bird on any of them for all of them. Each piece record keeps the two `u32`s that name it (`PieceRecord::id`, `index`), 56 bytes a piece where it was 48.

**A tree with neither** — a mesh whose motion contract is of the parts kind but which declares no perch and carries no structural table — offers a module its top alone, and the consumer says so once, the first time a module asks near it (`"a tree with no structural table and no perch offers a module its top alone"`, with its mesh, entry and instance). Every tree the flora solvers build carries the table since A45 (the broadleaf and the conifer were the two that did not; [flora](flora.md#the-structural-table)); a palm still has none and gets its top. **An imported tree** (a glTF or a bought container) has no motion contract at all: it gets the perches its file declares (a node named `perch…` or carrying `extras.perch.size_m`, [assets](assets.md#perches)) and, without them, the top of its bounds — the way to give a bought tree its branches is to declare them.

**A streamed world answers as a scene of instances does.** The forest proof of concept reported every support kind at zero with 416 animals in its streamed forest (its need 94). Reproduced against this consumer it was not the consumer's: `world_query_tests.cpp`'s streamed case (the same tree, post and boulders as placements of a generator, one boulder sharing the tree's tile) finds the limb, the perch and both tops on the code before A45 too, and the forest run's own summary reads `"support_queries": 0` — its module asks only for a bird within its own range of the walker, and none was. Its second counter ("Support sources (scene instances, bits)") counts instance answers alone, which a streamed world never gives.

**Why on the proxy.** The supports of one mesh at one scale are the same for every instance, so they are computed once with its proxy — the bounds of the triangles the proxy was built from, and the perches or the limbs scaled into its frame (`Proxy::supports`, `lo`, `hi`) — and a query only turns them by each piece's place: a rejection by the piece's bounding sphere, then a handful of perches or a tree's few hundred parts. A piece with no proxy (no surface to stand on) has no supports, which keeps "a place to stand" and "something that stops a walker" one idea.

**What it costs.** Nothing per frame and nothing while nobody asks: the records and the supports are built with the tile and the proxy. A query reads the held tiles (nine at the default ring) and allocates nothing. Measured in `world_query_tests.cpp` (no device, three pieces; 2026-11-14, the machine shared with other agents' builds and GPU runs, so upper bounds): a thousand rays in one step **0.40 ms in `msvc-release`** (0.4 µs a ray; 17.5 ms in `msvc-debug`), a thousand supports queries **0.81 ms** (28 ms in `msvc-debug`; 1,146 supports returned). Taken again with A45's records (`along`, `placement`, 56-byte piece records; 2026-11-15, `msvc-release`, the processors 71 to 97 % busy with other agents' builds, so again upper bounds): a thousand rays **0.60 ms**, a thousand supports queries **1.25 ms** (1,146 supports returned) — no slower than A43's beyond what the load explains. In a session (apps.md's end-to-end case) three queries — the orchard tree's 25 parts within 5 m the dearest — took 34 µs together in `msvc-release`.

**Testing** (`tests/world_query_tests.cpp`, no device): a tree of a trunk, a horizontal limb and a leaf slab (its motion contract and structural table in memory), a post declaring a 4 cm perch, and a ball for a boulder, on a floor. A ray stops at the trunk's face (3.8 m from 4 m out) and names the tree's instance; straight down through the leaf slab it reaches the floor; down onto the limb it stops on the limb's top; a 0.25 m sphere at the ball stops a radius short of it. The supports near the limb are the limb's top above the axis point nearest the asker, never the trunk, and none for a foot larger than the limb; near the post its perch alone; near the ball its top within the 5 cm proxy's sagitta of 1.4 m and facing up; from the middle all three, nearest first, `found` past the capacity. The same world streamed (A45: each piece a placement of the test's own generator, a second boulder sharing the tree's tile so a top is found on a compound of several children) gives the limb with its axis (+x) and the tree's placement name, the perch with no axis, both tops with their width across (1.5 to 1.6 m for the 1.6 m ball cut within 5 cm) and two names for the two rocks. The answers — five casts and three supports queries, `along` and `placement` included since A45 — are pinned by a hash of their bits, which GCC and Clang in the Linux containers reproduce.

## The tunables

Read once, by the host, into its walk header (engine-view's `walk.collision` block), so a replay collides with the recording's numbers.

| Tunable | Default | What it is, and what it costs |
|---|---|---|
| `walk.collision.spacing_m` | 1.0 | The ground heightfield's sample spacing. A metre is 34 × 34 samples a 32 m tile: 4,624 bytes of heights on the CPU (13,872 with a time-lapse's two fields) and 4,400 in the backend, measured below; half a metre is four times both. The erg's drawn grid is 1.5 m (0.5 m round the camera with `--terrain-rings`), so a metre is finer than what is drawn without the rings, and the walker's ground error against the drawn grid is in engine-view's summary |
| `walk.collision.radius_tiles` | 1.5 | The ring's radius, in tiles, to a tile's centre: the 3 × 3 tiles round the walker's own at a tile's centre, four at a corner — at least 25 m of ground in every direction, and 9 tiles held at most |
| `walk.collision.max_tiles` | 2 | Tiles made an update, the budget (twice as many let go): a walker crosses a tile in 21 s at a walk and 6 s at a sprint, and a tile's ring of three comes in as it approaches, so two an update spreads a crossing over two ticks. The first fill round a camera a walker is dropped from is unlimited |
| `walk.collision.mesh_error_m` | 0.05 | How far a proxy may stand off its mesh |
| `walk.collision.ground_error_m` | 0.05 | How far the collision ground away from the walker may stand off the drawn one under a time-lapse before its tile is rebuilt; under the walker it is `k_underfoot_error_m`, a millimetre, which is not a tunable (above) |
| `walk.collision.max_refreshes` | 2 | Tiles of refresh work a tick under a time-lapse, besides the ones under the walker |
| `walk.collision.prefetch_tiles` | 1 | How far past the ring, in tiles, a tile's ground is built ahead on the job system ([The ground built ahead of the ring](#the-ground-built-ahead-of-the-ring)); 0 builds nothing ahead. Not in the walk's header: it changes no body and no step, so a recording replays the same whatever it is |
| `walk.collision.prefetch_workers` | 4 | The workers engine-view's walker gives the builds ahead, unpinned ([Ahead of a running walker](#ahead-of-a-running-walker)); the slots are twice this. Not in the walk's header, for the same reason |
| `walk.collision.lead_s` | 4 | Seconds of the walker's velocity the builds also look along, at most 4 tiles; 0 builds round the walker alone. Not in the walk's header |
| `walk.collision.mesh_copies_mib` | 64 | MiB of tile-handed meshes' copies kept between builds; 0 reads a tile's meshes for every build. Not in the walk's header |
| `walk.collision.proxy_ahead_m` | 256 | Metres round the walker or the flying camera within which the scene's own meshes' proxies are built ahead, nearest first, one job a proxy ([A scene of authored meshes](#a-scene-of-authored-meshes)); 0 builds none ahead. Not in the walk's header: it changes no body |
| `walk.collision.hold_s` | 0 | Seconds in a row the walker is held where it stands at most while a tile its ring wants is still being built, the frame going on ([The walker held, not the frame](#the-walker-held-not-the-frame)); 0 never holds. **In the walk's header** (`hold_s`, above 0 only): it decides which ticks step |

## What it costs

**Bodies.** At most two a tile — the ground's heightfield, and one compound when the tile has pieces — so nine tiles are at most 18 bodies however many pieces they hold; the long-walk test's world never held more.

**Bytes** (`physics::World::shape_memory`, measured by the tests). At the default metre a tile's ground is **4,400 bytes in the backend and 4,624 of heights on the CPU** — 81 KB for nine tiles — and three times the CPU's under a time-lapse, which keeps the drawn pair's two fields beside the body's heights. A compound is about 110 bytes a piece (three of nine pieces: 984 bytes), so a building of the kit of boxes laid in sections, about 88 pieces, is some 10 KB; its pieces' proxies are about 16 bytes a triangle (two meshes of 268 triangles: 4,256 bytes), held once per mesh however many buildings use them.

**Time** (`msvc-release`, [bench](bench.md#measuring-on-a-shared-machine)). A ring change — the walker a tile further on, three tiles made (a 34 × 34 heightfield and a compound of a hundred blocks each), three let go, and the broad phase rebuilt — is **618 µs median and 375 µs at best** (`scene_collision.ring_change`, seven repeats, 2026-09-28; the machine was 95% busy with this change's own builds when the run started and 17% when it ended, and another agent held the GPU lock, so both are upper bounds): about 0.2 ms a tile made, so the default budget of two a tick costs under half a millisecond on the one tick in several seconds that crosses a tile's edge. A tick that changes no tile — the ring's update from the feet and a still ground's refresh returning at once — is **1.09 µs** (`scene_collision.tick`, same run). With the placements' shapes built through `BuiltShape` and adopted (2026-10-24, W71; the bench builds nothing ahead, so this is the path a tick that builds its own tiles takes): ring change **386 µs** median and 385 at best, tick 1.10 µs, a frame of moving sand 140 µs (others used 15–22% of the CPU and another agent held the GPU lock: upper bounds). **A frame of moving sand under a standing walker** — the blend on by two millimetres, the walker's tile rebuilt at it (its heightfield and body, the broadphase after), the walker carried, and the other tiles rebuilt as the 5 cm rule comes due, a third of one a frame — is **121 µs median and 119 at best** (`scene_collision.follow`, 2026-09-29, a repeat 130 and 120; others used 12% and 19% of the CPU and the GPU was 7–13% busy, so upper bounds): the frame's first tick pays it, and at 600 on the erg the walker's tile comes due every frame or few. Under a time-lapse a tile's refresh adds two evaluations of the ground's field over the tile's samples when its pair changes, which for the dunes is the terrain capability's cost and is not measured here: engine-view's summary reports the walker's field evaluations and its largest refresh in milliseconds ([apps](apps.md#walking)).

### The ground built ahead of the ring

**The expensive half of a tile is built before the ring takes it; the bodies are still made on the tick** (2026-10-24, roadmap W70 for the ground, W71 for the placements). `prefetch(at)`, which the walker's host calls once a tick before the ring's update, has every tile whose centre is within `Config::prefetch_radius_tiles` of the walker — engine-view sets the ring's radius plus **`walk.collision.prefetch_tiles` (1)** — and is neither held nor already built, its ground's heights and its placements' shapes ([below](#the-placements-built-ahead)) built on the job system `create` was handed (engine-view's walker owns a job system for it: one unpinned worker until T166, four since, [Ahead of a running walker](#ahead-of-a-running-walker)). When the ring activates the tile, the activation takes the build:

- **finished**: taken as they are (`Stats::prefetched`);
- **running on the worker**: the tick waits for that tile's build alone (`prefetch_waits`, `prefetch_wait_ns`, `max_prefetch_wait_ns`) — never for the queue behind it, and never for anything the renderer's rebuild is doing;
- **not started**: the tick claims it and builds it itself (`prefetch_inline`), which is what the activation cost before, and the worker skips it when its turn comes.

**A tick that waits can be seen waiting** (T482, 2026-12-25). `SceneCollision::prefetch_waits_begun()` is how many waits for a pending build have begun: a count from `create` on that never falls, one for each activation that found its tile's build running, so two for a tick that waited for two tiles. It is raised before the wait begins and not after it, because a blocked tick can say nothing: `Stats::prefetch_waits` and the wait's time are written once the wait is over, by the tick and for the tick, while this one any thread may read at any time. So it is at least `prefetch_waits`, and ahead of it only while a tick is blocked. It costs one atomic write, only when a tick is about to block; a tile found finished or not started writes nothing, and no other path raises it. **It is a test's meeting point and nothing more**: a case holds a build until the count reads above zero, so the tick is waiting when the build ends. Nothing in the engine reads it or decides by it, and a caller can only read it: `create` starts it at zero with the other counts and nothing else sets it.

**Why the bodies stay where they were.** Body creation order decides body ids, and body ids decide a character's contact order and so a recorded walk ([Why this shape](#why-this-shape)); the heights are an input the tick does not decide. So the build ahead is exactly the call the activation would have made — the same source, the same time, the same window — and the bodies it makes and their order stay on the tick the ring activates the tile: `scene_collision: the ground built ahead of the ring changes no body` walks a character 239 m across 30 tiles with the builds ahead and without, and its 4,800 states are the same. A build is made only where the ground is **still and read through a tile source** (an authored set, a host's source), or where there is no ground: a moving ground is evaluated at the drawn time the tick sets, and a provider's own `grid` is not one a worker may share — nor, then, is the ground a generator is handed to stand its placements on. Builds the walker left behind (past the radius and a tile) are let go, and a build is freed only after its job has returned. `scene_collision: a tile activated with its build pending waits for that tile alone` fills a ring of nine at once while the one worker is on one of its tiles, from a source that takes 40 ms a tile and holds that build until `prefetch_waits_begun` says the tick is waiting for it, builds past the ring held shut till the fill ends: exactly one build is waited for, that one, none is found ready, and the tick asks the source for the eight tiles it builds and no other (T199, T482).

### The placements built ahead

**The same build carries the tile's placements** (2026-10-24, roadmap W71). W70 left them on the tick, and with them the half of an activation that grows with what a tile holds: after the ground's reader stopped stalling, a tile of the forest POC's elder grove still cost its tick 7.8 ms, nearly all of it placements ([the measurement](../experiments/walk-stalls-2026-10-24.md)), and a tile of the streamed v8 forest (W73) holds a grove's trees, each at its own scale and so its own proxy. Now the worker that builds a tile's heights also:

- **asks each streamed entry's generator for the tile** (or takes the whole read's bin): beside the other builds where the generator says its `tile` is reentrant, and otherwise under one lock for every generator, one thread at a time, the worker's or the tick's, since such a generator's state may be scratch it writes ([Ahead of a running walker](#ahead-of-a-running-walker), T169);
- **finds or builds each piece's proxy**: the DAG cut at 5 cm and welded, and its mesh shape built by the backend (`physics::World::build_mesh`, [physics](physics.md#shapes-built-on-a-worker)) — the expensive half, a bounding-volume tree over the cut's triangles — into the cache, one proxy per mesh and scale, under the cache's lock, whichever thread asks first;
- **builds the tile's compound shape** over those proxies (`build_compound`), its pieces in the order the activation would have placed them.

**What stays on the tick**: the compound's shape is adopted into the physics world's table (`adopt_shape`, a slot and a reference), and the ground's heightfield shape and both bodies are made, ground first, in the ring's order — the activation's order, so the body ids and every contact a walker makes are the same: `scene_collision: the placements built ahead of the ring change no body` walks 239 m over 30 tiles of 24 slabs each, at four scales, stepping onto and over them, with the builds ahead and without, and its 4,800 states are the same (the tick's placements 6.8 ms over the walk without, 3.4 ms with, the rest the worker's 5.0 ms, in a debug build; the 3.4 are the activations whose build had not started, which the tick builds itself). Nothing in a shape depends on the thread that built it: the cut is a function of the mesh, the scale and the error, the backend builds the same tree from the same triangles, and the compound's children are in the generator's order.

**The leak rule.** A shape a build made is a `physics::BuiltShape`, which is in no table and holds the backend's reference: a compound a tile took is adopted and the build's reference dropped; **a build dropped before its tile was activated releases its compound with it**, once its job has returned; the proxies are the consumer's cache, kept for its life and released with it. So the physics world holds, at any time, the held tiles' heightfields and compounds in its table and, alive outside it, the cached proxies and the compounds of builds still pending — and nothing else. `scene_collision: a tile left before activation leaks no shape` holds it by the world's counts (`shape_count`, `built_shape_count`): builds round a camera finish, the ring takes nine tiles (nine compounds in the table, the others' still the builds'), the walker jumps 3 km and the builds left behind are freed with their compounds (four built shapes alive: the proxies), the ring there holds nothing, the walk back builds the nine again from the cached proxies, and with the consumer gone nothing it built is alive.

**Ahead of a walk that has not started.** A switch to walking drops the walker and fills its ring at once, on the tick it was pressed, so a build ahead queued on that tick is mostly not started when the ring takes it and the tick builds it itself — after the POC's flight to the elder grove, three of the seven tiles. So engine-view's walker also builds ahead **while flying**: every flying tick hands the camera to `prefetch` (`view::Walker::look_ahead`, [apps](apps.md#walking)), whose once-a-metre rule and radius are the walk's, so the tiles under the camera are ready when F is pressed and builds the flight leaves behind are let go. It makes no body and changes no step, so a recorded session replays the same.

**What it costs the tick now**: an activation whose build was ready spends its ground's move, a slot for the compound and the two bodies; one whose build was running waits for that tile alone; one whose build had not started builds it, which is what every activation cost before. The worker's time is in `Stats::ahead_ground_ns` and `ahead_placement_ns`, off every tick, and engine-view's summary carries both ([apps](apps.md#walking)).

### Ahead of a running walker

**A player's walk outran the build ahead** (T166, 2026-11-16). On the owner's walk of the forest proof of concept on batch 66, eight frames, 3.7 s in all, were this consumer building tiles on the frame thread, the worst 1,039 ms. Two kinds, read from the frame records' walk blocks:

- **A drop after a fast flight.** F pressed at 170 to 800 m/s fills the walker's ring at once (`Walker::drop`, the ring's unlimited first fill): 4 to 7 tiles, none ready — a flight at that speed leaves every build round the camera behind — so the tick built them one after another, 125 ms a tile on average and up to 500.
- **A sprint behind such a drop.** At 5 m/s a tile is six seconds of running, and the radius plus a tile should have had it ready; but one worker held about twenty builds the drop's radius had queued **in tile order**, so the tile the runner reached next, 3 to 4 s later, had not started, and the tick built it (108 to 248 ms).

A forest tile was dear because each build read every tile-handed mesh's whole container again (its scratch kept the last one alone): about 100 MB and 34 to 135 ms of a tile's 170 to 500 ms in the startup trace's `cluster read`, a few tens more hashing the recipe (`generator inputs`).

**What changed** (every one of them changes no body, so a recorded walk replays as before; the tests below hold it):

- **Several workers.** engine-view's walker gives the builds `walk.collision.prefetch_workers` (4) unpinned workers, where it gave one, so the ring a drop fills is built on all of them at once and the tick builds one of its tiles itself (`take_build`): a fill takes about as many tiles' time as the ring has tiles over the workers and the tick, not one per tile. A scene mesh's proxy is now cut and built outside the proxies' lock, as a tile-handed mesh's always was, so four workers building a forest's trees — each at its own scale, so each its own proxy — do not take turns behind it.
- **Handed over by need** (`Config::prefetch_slots`, which the walker sets to twice its workers). A build waits in the consumer until its turn and is handed to the job system most urgent first: its need is the time until the walker, going on at its velocity, comes within the ring's radius of the tile's centre — zero for a tile the ring wants now, and those are always handed over at once — and a tile off the walker's line waits by its distance at the walker's pace. At most the slots are waiting in the job system or running there, so a tile the runner reaches next is never queued behind tiles beside it, and a fast flight's builds do not pile up behind each other: a build the flight left behind is let go before any worker reaches it.
- **A lead along the walker's velocity** (`Config::lead_s`, `walk.collision.lead_s`, 4 s, at most `k_lead_max_tiles` = 4 tiles): `prefetch` takes the walker's velocity — engine-view's, from its place a tick ago, walking or flying, and zero at a drop — and builds round the point that far ahead as well as round the walker.
- **The meshes a tile hands are kept between builds** (`Config::mesh_copy_bytes`, `walk.collision.mesh_copies_mib`, 64 MiB): a build reads a recipe's container once and keeps of it only what a proxy is cut from — the collision's copy (`ProxySource::add`, [The collision's own copy](#the-collisions-own-copy)) at a floor `k_copy_scale_headroom` finer than the scale it was first asked at, and the perches, structural table and motion parts the supports read — so the next tile's placement of the same recipe, at a scale up to four times larger, is cut from the copy, word for word the cut a fresh read gives (proxy_source.h, "The floor"); a larger one reads it again and replaces the copy. The least recently used copies nobody is cutting from go first past the budget, and `Stats::mesh_copy_hits`, `mesh_copy_reads` and `mesh_copy_bytes` count them.

**Measured on the forest's staging** (2026-11-17, a pair in one lease: a replayed sprint, a flight at 800 m/s and a drop, twice — the smallest flight that reproduced the owner's drop, an input log of 32 key events replayed offscreen with `--replay-input`, 2,460 frames at 3840 x 2160, `--raster rt --shadows rt`, the bounce on, `--terrain-async`; the Windows session locked, other processes 44 and 48 % of the CPU and the GPU 99 to 100 % busy, so upper bounds): the drop's fill of seven tiles **962 ms before, 339 ms after** — seven built on the tick before; two ready, three waited for (126 ms) and two built on the tick after — and the run's worst frame 979 to 352 ms, frames over 33 ms 50 to 39, the median 17.24 to 17.20 ms. The second drop and both sprints found their tiles ready on either build. The engine's own streamed forest does not reproduce it: its procedural ground has no tile source, so nothing there is built ahead, and its 28 activations took 18 ms in all.

**Side by side** (T169, 2026-11-17). After the above, a drop at 800 m/s still cost 339 ms, because nothing the flight passed is a tile the ring then wants and the four workers' builds of the ring took turns at one place: `gather_placements` asked every generator's `tile` under one lock for every generator, since a generator's state may be scratch it writes (the ruins' assemblers were). A generator now says at registration whether its `tile` may be asked on several threads at once (`scene_gen::PlacementGeneratorDesc::tile_reentrant`, [scene_gen](scene_gen.md#a-tile-asked-on-several-threads)); a reentrant one is asked on the thread building the tile, beside the others, and one that says nothing keeps the lock, so nothing outside the tree changes. Every engine generator with a `tile` says so but two another row held that night (the channels, the village), and the ruins by a change: a call borrows its assemblers from a spare list. The bodies are untouched — still made on the tick in the ring's order — and the tile is the same bytes: the generator's answer is a function of its state, the tile and the context, the proxies are keyed by mesh and scale whoever builds them, and the compound's children are in the generator's order. On the 40 ms tile below, a ring of nine took 430 ms under the lock, one call at a time, and 88 ms side by side, five calls at once on four workers and the tick (2026-11-17, a debug build beside other agents' builds: upper bounds). The forest's drop pair was left for the merge's gate to fly (T166's replayed drop, the T166 build against this one).

**What is left**: a drop at 800 m/s still waits for its ring, now about one tile's build over the threads that build it rather than the generators' sum; the next step is a drop whose ring the walker waits for with its body held where it was, counted in ticks the input log can replay (built since, off: [the walker held, not the frame](#the-walker-held-not-the-frame)), or tiles cheaper still.

**Outrun** (T172, 2026-11-17). The owner's walk of the forest on batch 67 stalled 1,410 ms at a drop: a flight at 1,375 m/s, a hover of 0.83 s, F. Five of the ring's seven tiles were ready, one was waited for (27 ms) and one built on the frame thread in 1,360 ms, while the four workers built others in 0.25 to 1.1 s each — and at the hover's start all four were still on builds the flight had asked for and passed. On that world a build took 0.4 s at the median (87 builds, 37.6 s of wall time and 11.7 s of processor: the threads waited most of it), and a camera at 1,375 m/s crosses the builds' reach, 2.5 tiles of 64 m each way, in 0.23 s: every build a fast flight hands over is finished after the camera has gone, and holds a worker the hover then wants. So `submit_builds` hands **nothing** over on a tick whose velocity crosses the reach's diameter (`2 × prefetch_radius_tiles × tile`) in less time than a build takes here — an estimate (`Stats::build_estimate_s`) of the builds that ran, each weighed a quarter against the estimate before it — counted in `Stats::prefetch_outrun`. Builds already handed over run on; the flight lets go of the ones no worker has reached, as before. A walker (a few metres a second) and a drop (no velocity) are never outrun, and before any build has run nothing is. It decides only which builds are made and when, so no body changes and a recorded walk replays as before. `scene_collision: a flight that outruns the builds hands none over` holds it with builds of 40 ms: nothing handed over at 20 km/s, the same place's builds handed over at a walker's pace and at a drop.

**Where a build's time goes** (T172): the startup trace names, inside each `collision build`, every generator's `tile` (`collision generator`, the generator's name as the detail) and, for one that is not reentrant, the wait for the generators' lock apart (`collision generator lock`), a scene mesh's proxy cut and built (`collision proxy`), a tile-handed mesh's (`collision tile proxy`, around the kept copy's read), the copy of the scene's exclusion an entry's shapes are added to (`collision exclusion`) and the compound (`collision compound`). The owner's trace named 200 ms of those 37.6 s.

**The pair** (T172-2, 2026-11-18, one lease, the session locked, others' processor 73 to 94 %): the staging cut round the owner's drop, the owner's first 15 s replayed. Main's code: the drop's frame 1,016 ms, one tile built on the frame thread in 995 ms, six ready, 161 builds handed over. With the outrun rule: 594 ms, nothing built on the frame thread, one tile waited for 574 ms, six ready, 101 builds handed over. The rule took the inline build away; the wait that is left is a worker's build of the same tile, started at the hover, still running when the camera lands — still a stall a person feels, and nearly all of it the sward's mask reads (below).

**Where the sward's tile waits** (T172-2). On the staging cut the sward's `tile` was 32.5 s of the 46.9 s of 75 builds, at 28 % of a processor: blocked most of each call. Each call now ends with a `sward split` stage of no length whose detail is the call's wall time by part — the mask reads (and how many), the site, the ground, the exclusion, the forbs and the rest ([flora](flora.md#grass-sward-g90)). In the pair's second flight, of the sward's 28.2 s in 89 collision builds, **27.8 s were mask reads**: 512 a call, 305 ms a call at the median; the site, the ground, the exclusion and the forbs together 0.33 s. The same 512 reads in the rendered world's calls of the same flight took about 1.4 ms a call. The mask level ([tileset](tileset.md)) answers every reader through one lock and one read window of about 2 MiB, refilled under that lock whenever a tile is outside it; the sward read each of a 64 m tile's 64 mask tiles (8 m on the forest's level) once per row of cells, and the collision's four workers, on tiles far apart, each found the window moved and refilled it under the lock the others waited on. A call now reads each mask tile it covers once. A pair of its own in one lease (the same cut and flight, locked, others' processor 25 % then 42 to 49 %): the sward's call in a collision build 199 ms at the median before, 59 ms after; a build 354 ms before, 122 ms after (104 and 162 builds); the drop's frame 290 ms before (a wait of 271 ms), 118 ms after (99 ms); the flight's waits 1,140 ms before, 382 ms after. The 64 reads a call that are left still take 56 ms of each call's 59: the level's one window, refilled under its one lock for whichever reader is outside it, is the next thing to change, not the sward.

**What a walker stands on when it outruns all of this**: what it always stood on. A tile's bodies are still made on the tick the ring activates it, in the ring's order, so a walker never stands where its ring has no body and never falls through the ground; a build not started is built on the tick (`prefetch_inline`) and one running is waited for (`prefetch_waits`), and both are in every frame record's walk block ([apps](apps.md#walking)) — the inline build is the last resort, and it is counted. With `walk.collision.hold_s` above 0 the walker waits instead, up to that bound ([The walker held, not the frame](#the-walker-held-not-the-frame)).

**Testing.** `scene_collision: builds ahead of a runner, on four workers by need, change no body` walks the slabs' 239 m with four workers, the slots and a 4 s lead, and its 4,800 states are the ones whose ticks built everything themselves. `scene_collision: a drop's ring is built on every worker at once` fills a ring of nine tiles from a source that takes 40 ms a tile with one worker and every build queued, and with four workers by need: the ring's tiles alone are handed over, and three build at once (T199). `tile_mesh_tests.cpp`'s `a tile's mesh cut from a kept copy is the proxy a fresh read gives` walks rocks handed at two scales with copies and without: the same proxies, triangle for triangle and byte for byte, and the same rays' answers to the bit. `scene_collision: a drop's ring asks a reentrant generator side by side` fills that ring of nine with the 40 ms in the generator's `tile`, once under the lock (at most one call at once, and nine calls' 40 ms at least) and once reentrant (two; T199). `scene_collision: a ring built side by side on eight threads is the ring built alone` builds two rings of 21 tiles over the slabs and the tile-handed rocks on the tick alone and twice on eight workers: every held piece, proxy triangle and ray's answer the same, word for word.

**The workers parked, for a test** (T285, 2026-12-03; the tile set's half is [tileset](tileset.md#a-jump-waits-for-its-ground)). A case that gives the workers time — a sleep, a frame's rest, a spin on a shape count — and then asserts which build was ready, waited for or made on the tick asserts which thread got there first: a slower worker (a loaded machine, the gate's other legs) or a faster one changes the answer. So the consumer has a seam a case holds: `pause_ahead(true)` waits for every job handed over and from then keeps back every job it would hand the job system — a tile's build, a proxy ahead, a prop's proxy — as if queued behind a busy pool, so the tick that wants one takes it from the queue and builds it (`prefetch_inline`); `pause_ahead(false)` hands the kept ones over in order, and `settle_ahead` returns once every job handed over has returned. A case parks the workers while a frame's ticks run and settles them between frames, so each count is a function of the ticks and not of the scheduler: what was handed before a settle is done at the next tick (`prefetched`), what was handed while parked is built on its tick, and nothing is ever waited for unless the case starts a worker on purpose. Every job goes through one function (`hand_job`) whether paused or not, and the destructor lets the kept jobs go unrun, so a consumer destroyed while parked builds nothing. A session never calls either: no body, step or count of a walk changes, and engine-view's walker forwards them only for its tests (`Walker::pause_collision_ahead`). `scene_collision: parked workers build nothing until they are let go` holds the seam (a parked fill builds its nine tiles on the tick and nothing else, the kept builds run once let go, the next fill takes them ready, and a consumer destroyed while parked runs none). The cases that slept or spun for a worker settle instead: `a tile left before activation leaks no shape` (it slept 50 ms, which a loaded scheduler outlasts, and counted ready plus waited where it now counts ready alone), the tile mesh's leak case, the far forest's early proxy, and the runner's, the placements' and the side-by-side rings', which settle the start's builds once so a first fill takes a worker's whatever the machine. engine-view's `walk: a jump under the collision's workers lands on the builds they finished` flies the W239 jump under the default prefetch with the collision parked by frame ([tileset](tileset.md#a-jump-waits-for-its-ground)).

### A tile's meshes

**A mesh a tile handed collides too** (R145, 2026-11-11; the contract is [scene_gen](scene_gen.md#a-tiles-meshes), the drawn half [world](world.md#a-tiles-meshes-residency-by-reference)). A generator's `tile` may hand, with its placements, meshes only that tile names — a ledge, a scree patch, a wall's run — and a placement that names one (`resident + k`) had no body: `gather_placements` skipped every index past the entry's resident list, so a walker went through whatever a converted solver placed. Now such a placement gets a piece like any other, and its proxy is:

- **keyed by the mesh's identity and the scale** (`renderer::placement_mesh_identity`: the generator and the recipe's bytes), never by where a tile listed it, so two tiles handing one recipe share one shape and the proxy a walk finds does not depend on the order its tiles came in;
- **built from the recipe, with no device and no GPU scene**: `renderer::load_placement_mesh` under the scene's own options (`SceneData::mesh_options`) is the load's per-mesh pass — the mesh generator registry and the derived-data cache — so the collision builds into the cache entry the renderer's residency reads, and whichever of the two asks second pays a read. The cut is the one every proxy has (`cut_proxy`: the coarsest clusters within `walk.collision.mesh_error_m`, welded), from the mesh's own DAG rather than the scene's merged one;
- **built outside the proxies' lock**: a recipe on a cold cache is a solve, and the tick must not wait behind a worker's. Two threads may then build one key at once; the second finds the first's and drops its own. A build keeps the last mesh it loaded, so a tile's two placements of one mesh at two scales load it once;
- **resident by the collision's own tiles**: a gather takes one reference per proxy it names, the reference goes to the tile with its body and is given back when the ring lets the tile go — or when a build ahead is dropped unactivated — and a proxy nobody names is released with its shape (`Stats::tile_proxies`, and the triangles and bytes fall with it). That is the residency the drawn mesh has, by the collision's ring instead of the renderer's, and it is why this half of the cache does not only grow.

A mesh that will not build (a generator this executable does not carry, a recipe its generator refuses) has no body and says so once per build, with the generator's sentence; the tile's other pieces are unaffected. **What it costs**: `tile_mesh_tests.cpp`'s first case holds nine tiles' rocks — 18 proxies (each rock at two scales) of 3,946 triangles, 63,940 bytes of shapes and 2,592 of compounds — in a debug build beside other agents' work.

### A scene of authored meshes

(2026-11-26, roadmap W200; the Toronto proof of concept's gap G-T37.) **A landing on a city of imported buildings froze the window for 38.9 s**: one activation of the walker's collision, the longest gap between frames 18.6 s, and over a seven-minute walk the proxies' builds summed to 644 s for 1,332 proxies of 13.57 M triangles, about twenty thousand triangles a second. A synthetic landing there measured the same at the 5 cm cut and at 25 cm (41.5 and 37.8 s), so the detail was not the cost.

**The fixture** (`tests/support/facade_fixture.h`, shared by the cases and the bench): a city block of facades read whole, each a wall with a grid of openings whose reveals are 0.1 to 0.3 m deep and a sill under each, so the 5 cm cut keeps every triangle, and **each reveal, pane and sill face its own four vertices**, as an imported mesh arrives: the import's weld keys on the normal (geometry's `weld_vertices`), so a building's vertices are split at every crease. Eight facades of about 45,000 triangles, each placed at eight scales of its own, are 64 proxies none of which is shared, 2.85 M triangles, over nine 32 m tiles round a drop in the street at the middle.

**Where a proxy's time went** (before any mend; the drop with no job system, the tick building all of it; `msvc-release`, others' processes 80 to 100 % of the CPU, so upper bounds; `Stats::proxy_cut_ns` and `proxy_shape_ns`, new for this, split `proxy_ns`):

| Stage | Time of the drop's 25.2 s | Triangles a second |
|---|---:|---:|
| the container's read or the scene's copy | none on the tick: a scene read whole is cut from the collision's own copy, made at `create` (60 ms for the eight meshes) | — |
| the cut and the weld (`cut_proxy`) | 20.5 s (82 %) | 139 k |
| the backend's tree (`build_mesh`) | 4.6 s (18 %) | 620 k |
| the compound, the bodies | under 10 ms | — |
| a lock held across any of them | none: the proxies' lock is held round the cache's lookups alone, and a scene read whole asks no generator | — |

The same block welded (its reveals sharing the wall's vertices, as no import leaves them) took 5.4 s, the cut 1.9 s of it: **the weld was quadratic in the cut's vertices**. It keyed the source vertex to the proxy's vertex in a `FlatMap`, a sorted array, which inserts by moving everything after the key; a cut inserts a key a new source vertex, so a mesh of n vertices moved about n² / 4 entries — and an imported building, split at every crease, has about as many vertices as triangles. The Toronto landing's twenty thousand triangles a second is that curve at its larger buildings.

**Mend 1: the weld is a hash map** (`PlacementScratch::remap`, `HashMap`). The same keys meet the same first vertex, so the proxy is the same, vertex for vertex and index for index (every existing case's answer stands, the pinned hashes included). The pair, the same block and drop, interleaved after, before, after: the drop **25.2 s before, 5.2 and 5.3 s after**; the cut 20.5 s against 0.56 and 0.55 s; the backend's tree 4.6 s either way; the worst tile's activation 5.0 s against 1.3 s; 113 k triangles a second against 553 k and 540 k. One proxy by size (`scene_collision.proxy_build.*`, a consumer made over one facade and its tile activated, two runs each, others 91 to 99 %): 11 k triangles 29 and 38 ms before, 21 and 18 after; 46 k 295 and 275 before, 80 and 92 after; 185 k **3.08 and 3.51 s before, 0.31 and 0.40 s after**, 53 to 60 k triangles a second before and 460 to 600 k after. What is left of a proxy's build is the backend's own tree, at about 600 k triangles a second a thread, which this row leaves as the backend builds it: a cheaper tree setting would change the order a contact's triangles are met in, and so the walk. **The weld's table is sized for its cut** (the mend after the row's review): a `HashMap`'s `clear` zeroes every bucket it has, and a thread's scratch is reused, so after one large proxy every small cut paid for the large one's table. The cut counts its clusters' corners first, a bound on its vertices, and a table of more than four buckets a corner is let go and grown again from empty; a run of cuts of one size keeps its table and allocates nothing. `scene_collision.proxy_build.11k_after_185k` is the 11 k facade's cut after the 185 k one's on one tick: the same before and after within the machine's noise (`msvc-release`, interleaved three times each, others' processes 48 to 85 % of the CPU: medians 12.8, 13.6 and 13.4 ms after against 12.8, 15.6 and 13.7 before, the fastest repeat 12.5 to 13.0 either way), since the 185 k facade's table is about 2 MB to zero, a tenth of a millisecond; a city's largest import, of millions of triangles, makes it tens of megabytes a cut, which is what the mend is for. `scene_collision: the weld makes the proxy the sorted map made, word for word` holds the hash map to the rule the sorted map kept: the first row's proxies, held with `Config::keep_shapes`, against the same cut welded by a `std::map` of the test's own (the first vertex met for a source index wins), every vertex's three words and every index the same.

**Mend 2: a scene's own meshes' proxies are built ahead** (`Config::proxy_ahead_m`, `walk.collision.proxy_ahead_m`, 256 m; engine-view's walker sets it beside its other builds ahead). A proxy of a scene instance's mesh — a scene read whole, or a streamed scene's prefix — is one a mesh and scale, known at the load, the same whichever tile asks and never stale. So `create` keeps a row a binned instance (where it stands, its proxy's key), and from the first `prefetch` on, the rows within the radius of the point it is handed are ranked nearest first by where each mesh stands — the centre of the instance's bounds, never its origin, which an import keeping its vertices in its tile's coordinates under identity instances (as the Toronto session's buildings are placed) puts at one point for the whole city — (again once that point is 8 m on) and their proxies handed to the job system from the head of the ranking, **one job a proxy**, at most `prefetch_slots` (or four) at once, **whatever the walker's speed**: the outrun rule ([Ahead of a running walker](#ahead-of-a-running-walker)) is about a tile's whole build, whose generator's answer is the tile's, and does not hold these back. A tile's build or the tick that asks for a proxy a job has not started takes it from the job and builds it (`Stats::proxy_ahead_claimed`); one a job is running waits for that proxy alone (`proxy_ahead_waits`, `proxy_ahead_wait_ns`) — never for the queue behind it. **What a flight left behind is taken back**: the workers take the oldest first, so at 1,400 m/s the slots' worth handed over stood ranked 400 m back, ahead of the landing's own builds, and the destructor built every one of them before it returned. At every ranking, and in the destructor first, a proxy handed over that no job has started and whose row is now out of range is moved from queued to done and dropped from the hand-overs by key (`Stats::proxy_ahead_withdrawn`); its job, when a worker reaches it, finds it done and returns at once, and its record is made again for a later hand-over. So the destructor waits for the jobs running and for the queue to be popped, never for a build nobody will use. **The hand-over takes no lock across the job system**: a job system whose queues are full runs the job on the caller (`JobSystem::schedule`), and the job takes the proxies' lock, so the records are made and named under the lock and scheduled once it is let go (a host handing `create` a shared, saturated job system deadlocked the tick on a `std::mutex` locked twice before). An asker moves a record from queued only under the lock too, so the tick's withdrawal and an asker never both think they took it. **No body changes**: a proxy is a function of its mesh, scale and error whoever builds it, and the bodies are still made on the tick in the ring's order. `scene_collision: the block's proxies built ahead change no body` walks a character into a facade for 2,400 ticks with the proxies built on four workers from the first tick and with every proxy built on the tick, and the states are the same, tick for tick, the walker held at the facade's sills less its radius.

The pairs (`msvc-release`, the full block, engine-view's walker's settings — four workers, tiles a tile past the ring and 4 s along the velocity, eight slots — the drop's tick alone timed; two runs each, others' processes 59 to 100 % of the CPU): after a hover over the street, the drop's tick took the same with the proxies ahead and with the tiles' builds alone (`scene_collision.landing_ahead`: 1.36 and 1.56 s against 1.46 and 1.41 at once, 1.22 and 1.17 against 1.29 and 1.13 after 250 ms, 0.45 and 0.37 against 0.94 and 0.33 after a second), because a hovering camera already has the ring's tiles built ahead. After a fast flight, where the outrun rule holds the tiles back, it is a little better (`scene_collision.landing_flight`, 1 km at 300 m/s, the drop at once: 777 and 315 ms against 1,175 and 362 ms; at 100 m/s nothing is outrun and both find the ring ready, 3.4 and 0.2 ms against 6.0 and 3.3). So mend 1 is the landing's cure, and mend 2 the part of it a flight's speed no longer decides.

**Who pays, and what bounds the memory.** Every interactive engine-view session, and every replay of one, starts the walker, and its `look_ahead` runs at every flying tick, so **a session that only flies builds and keeps the proxies within 256 m of its path** — that is the design, since a landing wants them, and it costs a flight workers' time and memory, never a body or a step. An offscreen flight or benchmark starts no walker and pays nothing. The proxies built ahead are kept as every scene mesh's proxy is, for the consumer's life ([Not yet](#not-yet)), and beside each a record of its hand-over (under 200 bytes; a withdrawn one's is made again, so a flight keeps one a proxy it built and a few slots' worth besides): the radius bounds what a walk asks for to the scene's meshes and scales within 256 m of where the walker or the camera has been, and the scene's own set of meshes and scales bounds it whole (the Toronto city's 1,332 proxies were 335 MB at 5 cm). `stats()` copies the proxies' counters in under their lock whenever it is read, so the summary and a case read the builds ahead as they stand rather than as the last activation saw them. Letting go of a proxy no held tile names is still the next step; a proxy kept in the derived-data cache, so a second run builds none, is the one after (it needs the backend's shape written and read back to the same bytes and the same answers on every compiler).

**The frame that still waits** for a landing whose ring is not ready, a second or so of a block's at a fast flight's end, has its cure behind a switch that is off: [the walker held, not the frame](#the-walker-held-not-the-frame). With the switch off the waits are counted: a tile build's in every frame record's walk block (`prefetch_waits`) and the summary, a proxy's in the walk summary alone (`proxy_ahead_waits`, `ms.proxy_ahead_wait_total`; apps.md, "Walking") — the frame record has no field for it yet.

`tests/authored_mesh_tests.cpp` (no device; a block of small facades, about 1,400 triangles each, so a debug build runs it in seconds; the full block's times are the bench rows'): the drop with no job system builds 64 proxies of every triangle the facades have, and splits their time; after a hover with the proxies alone built ahead (no tile's build), the drop's tick takes all 64 from the cache, none waited for and none taken from a job; and the walk above, whose counts, read once the jobs have returned, account for every proxy handed over (built, taken or withdrawn). Since the review's mends, with a worker held busy by a job of the test's own so the job system's answer is the case's: a hand-over of sixteen into queues of two, most of them run on the tick by the full job system, returns (`a proxy's job run on the tick by a full job system returns`); a drop whose eight nearest proxies are still queued takes all eight from their jobs and builds them, waiting for none (`a drop takes the proxies no job has started and builds them`); a flight at 1,400 m/s along a 4.5 km strip of sixteen facades hands each over as it comes within 256 m and withdraws fifteen, the drop at its end takes the sixteenth, and the worker released builds none (`a fast flight's proxies left behind are withdrawn, not built`); with four workers, the block in its tile's coordinates under identity instances hands over within 22 m of the street the same twelve facades the placed block does (`a mesh in its tile's coordinates is ranked where it stands`); and the weld against its reference, above.

### The walker held, not the frame

(2026-12-22, roadmap W200; `walk.collision.hold_s`, **off** at its default of 0; written and not yet measured.) **On a tick whose collision ring wants a tile no worker has finished, the walker's step is not taken, and the frame goes on.** The next tick asks again, and the walker steps from the tick the ring is whole.

**What blocks without it.** A tick's step moves the ring, the ring activates the tiles round the feet, and an activation takes its tile's build as it finds it (`take_build`): finished, running on a worker (waited for), or not started (built there). The last two hold the frame's thread, and no frame is submitted while they do. It happens where the builds ahead were short of the ring: a drop at a fast flight's end, where the outrun rule held them back; a game's teleport, whose target's collision nothing builds ahead; a runner whose next tiles are slow; and a session's own first drop. [The wait for a jump's ground](tileset.md#a-jump-waits-for-its-ground) (W239) does not cover it: that asks whether the ground's *tile set* is read, never whether the collision over it is *built*, answers at once on a scene with no authored ground, and governs jumps alone, never a step across a tile's edge.

**What "not built" means.** `ring_ready(at)`: every tile whose centre is within the ring's radius is held, or its build has finished. A build queued or running is not. A build that **failed** is finished: its tile gets no better by waiting, and the activation says what it always said. A wanted tile nobody has begun is not ready, and the question makes the next `prefetch` look for tiles again, which it otherwise does once a metre walked, and a held walker walks none. Where nothing is built ahead (no job system, `prefetch_tiles` 0, a ground a time-lapse moves, a provider's own grid) the answer is always ready, since no worker is on the way: those ticks build as they did. The ring's order and budget are untouched, so the bodies made and their order are the ones a walk with every build ready makes.

**What a held tick is.** A tick like any other, numbered and hashed, on which the walker is exactly where the last step left it: feet, fall speed, stance, eye height, doors and the walk's hash. No gravity acts, so **a walker held in the air stays in the air** and falls on from there. It is not put on whatever ground is ready: a walker never stands where its ring has no body. The look still turns (an orbit's camera too, the body's heading not, since that turns with a step); a crouch held is read at the next step, and a jump or an interact pressed on a held tick is not kept, because one that came a second late is one nobody asked for. A game's door toggles wait for the next step, its props' bodies are made at it, and a door part way through its swing stands. `world_time_s`, the sun and the wind go on, and so does **the game module's tick**, which sees a walker standing still: it is called with the same functions and the same frame, and the game's ABI has not changed.

**The bound.** `hold_s` is the most seconds in a row, kept in ticks. At the bound the step is taken as today: it builds the missing tile or waits for it, and goes on doing so until a step finds the ring whole, so one long wait is never followed by another. A build that never comes, a pool that is gone or a queue that never moves therefore costs the walker `hold_s` and then the stall it always cost; it never leaves a walker stuck. What is not bounded is what never was: a build a worker has begun and never returns from. A live session also stops holding once its list is full (`k_hold_runs`, 4,096 runs, made at the start so that recording one allocates nothing).

**A jump waits for its collision too.** Under a hold a drop or a teleport lands once its ground is read *and* its ring is ready (`Walker::ring_ahead`: the builds handed over round the target from the tick it was asked for), or at the longer of `landing_s` and `hold_s`. While a teleport waits **the walker is held**, where without a hold it walks on: the builds ahead go round one place, and taking the feet's and the target's in turn would let go of each on the other's tick. A jump whose ring is short at the bound lands and builds the rest on its tick, as today.

**A replay honours the recording's holds, not its own builds.** Which tick a build was late for is the machine's, and the walk's hash must not be, so a live session records its runs of held ticks in its header's walk block, `holds` (`[tick, ticks]` each), beside the bound it ran under (`hold_s`, written only above 0). A replay holds on exactly those ticks: on a faster machine it still holds, and on a slower one a step waits for any build the recording did not wait for. W239's `landings` could not carry this: they are one number a jump, counted from its press, and a hold falls on a tick of a walk with nothing pressed; the rule (live records, a replay honours) is the same one. A tick held for a waiting teleport is not in `holds`, because the teleport's entry in `landings` already says it. **A walk that may hold is written under a walk version of its own** (`view::k_walk_version_held`, 7 beside version 6): an engine-view from before the hold passes over both fields and would step on the held ticks, ending somewhere else without saying so, and it refuses a version it does not know. A header without `hold_s`, every log before this, holds nothing and keeps `k_walk_version` and its bytes; a block whose version and `hold_s` disagree is refused.

**Counted**: `Walker::timing`'s `hold_runs`, `held_ticks`, `held_landing_ticks` and `holds_expired`, and the summary's `walk.hold` when a session may hold ([apps](apps.md#walking)). **Off**, a walking tick reads one integer more, and a waiting jump another; nothing is asked of the collision and nothing is written. **On**, a tick walks the ring's nine to sixteen tiles against the held tiles and the builds, and allocates nothing of its own; the builds it brings on allocate as a tile's always did.

**What it does not hold for**, so where the frame's thread can still wait or build. `--walk`'s own first drop, before the first tick; a prop's proxy, taken at once by a drop and otherwise at the update it is due (`finish_prop_proxy`), built or waited for there if no worker has finished it, since a prop is no tile of the ring's; the ring put back round the feet by a refused teleport; a scene with no terrain, whose collision is made whole on the first tick a drop asks for it; a teleport asked again near the end of its wait, which keeps the first one's clock; a job system whose queues are full, which runs a build on the thread that hands it over; the *making* of the bodies from finished builds, two tiles a tick; and everything under a time-lapse. And a bound that ran out, a full list of runs, and a replay on a machine slower than the recording's, as above.

**Testing.** No device. `scene_collision: a ring is ready once every tile's build has finished`, `a ring that is not ready has its missing tile begun` and `a fill that waited for a ready ring takes finished builds alone` hold the question by counts, the last with a source of 40 ms a tile. In `walk_ground_tests.cpp`, with the workers let go when the case says: `walk: a walker is held for a late tile, and a replay holds on the same ticks` (with fast builds, slow ones, none, and the workers left to themselves), `with no hold the walk is the one it always was`, `a hold ends at its bound where a tile is never built` (and a frame that goes on being held allocates nothing), `a teleport under a hold lands on the builds its workers finished`, `a teleport under a hold waits to its bound for a ring that is never built`, `a walker held in the air falls on from where it was` and `a header's holds are read whole or refused`; in `walk_tests.cpp`, `a held walk's log is written under a version of its own`. The bench's `scene_collision.landing_held` is `landing_flight`'s two flights with the drop held until its ring is ready: the drop's tick is the time, and **the ticks held are its `items`**.

### A mesh a kilometre across

(2026-12-04, roadmap W272; the Toronto proof of concept's gaps G-T76 and G-T37.) **The city's ground, streets and rail are each one imported mesh about a kilometre across**, and a scene read whole bins an instance on every 32 m tile its bounds reach (its bounds the union of its clusters' spheres at every level of its DAG, which reach past its triangles: the fixture's kilometre sheet, whose triangles reach 1,089 tiles, is binned on 2,112). Until W272 each of those tiles' compounds held the mesh's **whole proxy** as a piece: one shape a mesh and scale, shared, so not nine copies in memory, but built whole at the first activation that asked for it (or ahead, within 256 m of the centre of its bounds: [A scene of authored meshes](#a-scene-of-authored-meshes)), and drawn whole by every held tile, so the city's nearest tile alone passed the draw's budget of a million lines and no frame drew one ([Seeing the collision](#seeing-the-collision)).

**The fixture** (`tests/support/facade_fixture.h`'s `Sheet`, passed to `facade_scene`): under the block of small facades, a sheet a kilometre across centred on the street, in squares each its own four vertices at three heights a kerb apart (0, 0.1 and 0.2 m, no two squares sharing an edge at one height), so no level of its DAG merges two squares and the 5 cm cut keeps every triangle, as a city mesh's pavings and kerbs do. (Laid flat, its corners weld and its DAG's coarse levels are 76 triangles at no error, which is why the first fixture showed nothing.) 10 m squares (20,000 triangles) in the cases, 2 m (500,000, about one of the city's meshes at the walk's 0.25 m cut) in the bench.

**Measured first** (the drop at the street with no job system, `msvc-debug`, the cases' fixture, others' builds on the machine, so upper bounds): with the whole proxy in every tile the drop took 1,846, 1,034 and 1,079 ms over three runs, the worst tile's activation 583, 317 and 331 ms — the tile that built the sheet's 20,000-triangle proxy, the backend's tree of it most of that — and each of the nine tiles held all 20,000 of the sheet's triangles, of which 32 reach the tile. That is the cause G-T37's remaining stall and G-T76 share: the whole of a kilometre's mesh, in every tile.

**The mend: a mesh is cut to its tile at the tile's build** (`Config::clip_tiles`, `k_clip_tiles` = 9; 0 cuts none). `create` marks a binned instance whose bounds reach more tiles than a ring of nine holds — so it is never held whole by any walker — and gives it no row ahead (its whole proxy is never built). A tile's build asks for that instance's **cut to the tile** (`add_clip_piece`, `clip_proxy_for`): the whole proxy's selection (`cut_proxy`, the same error), less every cluster whose sphere (`ProxySource::Sphere`, its tree's since W286, never on disk) misses the tile's square widened by `k_clip_skirt_m` (1 m), less every triangle whose box in the tile's frame misses that square: the same floats in the same order, the piece standing where the whole proxy stood. The cut is keyed by the instance and the tile, kept by the tiles that hold it (the reference-counted cache a tile-handed mesh's proxies use, [A tile's meshes](#a-tiles-meshes)) and let go with the last of them, so the cuts resident are the held tiles' and no more (`Stats::clipped_instances`, `clip_proxies`, `clip_triangles`, `clip_builds`). The skirt is the capsule's reach past a tile's edge: a walker on a tile's edge meets the surface either side in the two tiles' cuts, as it meets a facade across an edge in both tiles.

After (the same drop and runs, each beside its pair): 1,114, 809 and 861 ms, the worst tile 166, 127 and 126 ms; each tile holds 32 of the sheet's triangles, 288 in the nine against 180,000; the resident proxies 2.16 MB against 2.68 MB with the whole (the facades' are the rest). At the city's density (`scene_collision.landing_kilometre` and `.whole`, the 2 m sheet of 500,000 triangles under the block, `msvc-release`, two runs, others' processes 20 to 24 % of the CPU, so upper bounds): the drop **837 and 842 ms whole, 81 and 81 ms cut**, the whole proxy's build nine tenths of the landing. No proxy's form on disk changed (the collision's proxies are built in memory, from the collision's own copy), so no derived version constant moved.

**What the walker meets.** The walk over the fixture (`walk_city`: 4,800 ticks at 240 Hz, south into a facade, along it east across two tiles' edges, south-east over the bare sheet across a third) is not the same bits cut and whole: with the whole proxy every held tile's body held the surface under the walker, so it met each triangle there in nine bodies at once, where the cut leaves it in one ([a triangle has one tile](#a-triangle-has-one-tile); before W286, in the one to four bodies whose tile or skirt it reaches), and the solver sums different contact lists (the first state differs at tick 33, the landing). The walk is the same walk: the feet at most 0.68 mm apart at any tick (0.35 mm before W286; the case holds them within a millimetre), the same 15 tiles activated, the same end. The cut walk run twice is the same 4,800 states.

`tests/kilometre_mesh_tests.cpp` (no device): each of the nine tiles holds exactly the whole proxy's triangles that reach it or its skirt, the same floats in the same order, and none else (32 a tile; `own_reach_m` 0, the rule before W286), and by the default rule exactly those whose centre stands in the tile, each in one tile; the cuts go with their tiles and are built again on return; the draw's lines are the same bit for bit cut and whole, within a budget the whole drawn whole passed; the walk above; and the drop builds nine cuts and never the whole proxy. `scene_collision.landing_kilometre` and `.whole` are the drop at the city's density in `msvc-release`.

### A mesh tens of kilometres across

(2026-12-05, roadmap W275.) **Until W275 an instance whose bounds reach more than 4,096 of the collision's tiles had no body anywhere, without a word.** The rule (`a scene-sized mesh is ground, not a piece`) was older than the cut: binned whole, such a mesh was an entry in every tile's bin and its whole proxy in every held tile's compound, and the one mesh a scene could hold that large was its ground. But the ground provider's own terrain mesh never reaches the bins (`SceneData::terrain_mesh` is the heightfield's, [What gets no body](#owned-data)), and the bounds are the union of the clusters' spheres at every level of the DAG, which reach well past the triangles: W272's kilometre sheet, whose triangles reach 1,089 tiles, is binned on 2,112, and the same sheet turned 30 degrees and stretched 1.5 by 0.75 passed 4,096 and fell through. A city's imported ground, streets or rail a few kilometres across, or one turned off the grid, is that mesh.

**The mend: a cut instance is never binned.** Since W272 an instance reaching more tiles than a ring holds is cut to each tile at the tile's build and never held whole ([above](#a-mesh-a-kilometre-across)), so what was left of the rule's reason was the bins: an entry a tile its bounds reach and a list in each, sorted on insertion, growing with the mesh's area (a 30 km mesh reaches about 900,000 tiles). `create` now keeps a cut instance as one row (`ClipRow`: the instance and the rectangle of tiles its bounds reach, 20 bytes), in instance order, and a tile's build merges the rows reaching it with its bin in instance order, so the compound's children are in the order the bins alone gave them and nothing a kilometre's cut held moves. Whether a tile can hold placements at all, which with no ground provider decides whether a tile is built ahead, counts the rows beside the bins, so a scene whose only instance is cut (an imported ground alone) builds its tiles ahead as before. The cut itself is W272's, unchanged: the same floats, the same skirt, held by the tiles that hold it.

**What is still refused is refused by name.** An instance that is not cut is held whole through every tile's bin it reaches: a declared box (W206; a box is never cut) or any mesh under `Config::clip_tiles` 0. Past `k_max_binned_tiles` (4,096) it has no body, is counted (`Stats::refused_instances`) and named by a warning at `create` (`an instance reaching too many tiles to be held whole has no body`, with the instance, the mesh, its name, the tiles and the limit). `Stats::bin_bytes` is what the bins hold.

**Measured** (`tests/kilometre_mesh_tests.cpp`, no device, `msvc-debug`; counts and bytes, which the machine does not move). The turned and stretched sheet's bounds reach 5,070 tiles: held whole (`clip_tiles` 0) it is refused and named once; cut, the nine tiles round the block hold 346 of its triangles, every one reaching its tile or skirt, the compounds 8,192 bytes against 7,704 with it refused; the seven tiles the ring holds 600 m off its middle across its short side, inside its bounds and 225 m off its triangles, each ask for their cut and hold none of it; and W272's walk over it ends on it, at (109.9, 0.0, 25.0), 15 tiles activated and 15 cuts built, where before W275 the walker fell through. **The bins**: with the kilometre sheet binned whole on its 2,112 tiles they hold 91,676 bytes, about 43 a tile; with it cut, 708 (the block's nine tiles and the sheet's row). The same sheet stretched thirty times, 30 km on a side, costs the bins the same 708 bytes, and the nine tiles round the block hold 32 of its triangles (compounds 8,448 bytes); binned at that rate it would have been about 39 MB over some 900,000 tiles (computed, not measured), each inserted into a sorted array. **The copy** is 2,505,940 bytes for the block and the sheet at either size: the sheet's 20,000 triangles are every level of its DAG at any cut, so the copy weighs the mesh, never its reach.

**What it still costs.** The collision's own copy is the mesh's, not its tiles' ([The collision's own copy](#the-collisions-own-copy)): a mesh tens of kilometres across at a city's density is copied whole, once, at whatever it weighs. A tile's cut tested every cluster of the copy's mesh against the tile until W289; it now reads its share through a tree over the mesh's clusters ([below](#a-tiles-cut-reads-its-share)).

### A tile's cut reads its share

(2026-12-05, roadmap W289.) **Measured first.** A tile's cut of a cut instance (`cut_proxy` with a `Clip`) put every cluster of the mesh's copy where the piece stands and tested its sphere against the tile, so its cost was the mesh's clusters. `Stats::clip_clusters_read` and `clip_clusters_selected` count, over the cuts built, the clusters read and those selected (in a host building tiles on workers they are upper bounds: a cut is counted before the check that drops a duplicate another thread built meanwhile, which counts no `clip_build`; the cases below make every cut on the calling thread); `tests/kilometre_mesh_tests.cpp` counts beside them the clusters whose sphere reaches the tile at any error (the cut's own sphere test, made by the case over every cluster). The drop at the block's middle, nine cuts, with W272's cut:

| The sheet | Read | Reach their tile | Selected |
|---|---:|---:|---:|
| W272's kilometre, 10 m squares (1,515 clusters in the copy) | 13,635 | 510 | 82 |
| turned 30 degrees and stretched 1.5 by 0.75 (W275) | 13,635 | 776 | 130 |
| stretched to 30 km | 13,635 | 390 | 54 |

So a tile's cut read 166 clusters for each it selected on the kilometre sheet, and 27 for each that reaches its tile at any level of the DAG; the sheet's coarser levels cannot merge its squares, so every level reaches the tile with the triangles of the level below. At a city's density the share is smaller still: on the sheet alone in 2 m squares (`scene_collision: a tile's cut reads its share of a city's ground`, `msvc-release`), a kilometre across, 500,000 triangles and 38,878 clusters in the copy (every level of its DAG), the nine cuts read 349,902 clusters where 1,453 reach their tiles and 397 are selected, 881 read for each selected; two kilometres across, 154,565 clusters, they read 1,391,085 for 379 selected. A city's ground tens of kilometres across at the walk's cut is a hundred times that again, read by every tile's cut.

**The mend: the cut mesh's clusters as a tree** (`ClusterTree`, `proxy_source.h`). `create` builds one for each mesh a cut instance places, once, over the copy's clusters in the mesh's own frame, so one tree serves every instance of the mesh and every tile; it is read only after, so the workers' cuts read it with no lock. Its leaves hold up to four clusters, ordered by the size class of their sphere (the radius's float exponent) and then the Morton code of their centre, 18 bits an axis, a tie broken by the cluster's index; a node is the box round its clusters' centres and the largest of their spheres, and an inner node's two children are its run halved by count. A tile's cut (`Clip::tree`) asks it for every cluster whose sphere may reach the tile's square: a node's box goes to the tile's frame through the instance's scale and turn, which is linear, so it is the box round its middle's image, as wide on each axis as the map's row of absolute values times the half-extents, widened by the largest sphere times the scale's largest axis and by a margin of 1e-5 of the magnitudes it summed plus 0.1 mm, far past the float rounding of the cut's own test and of this one. The clusters come back sorted ascending, and the cut makes its own test on each, exactly as it did on every cluster: **the same clusters selected in the same order, so the same triangles, welded the same way**. The tree decides only which clusters are read.

Why a tree over the mesh's own frame and not a grid of world tiles: a grid by the collision's tiles is a grid per *instance* (the tiles depend on where the instance stands and how it is turned), an entry a tile its clusters reach, which for a mesh tens of kilometres across is the bins W275 took out ([above](#a-mesh-tens-of-kilometres-across)); the tree is the mesh's, its size the mesh's clusters, whatever the mesh's reach or its instances' count. Why the size class first: a DAG's coarse clusters are few and wide, its fine ones many and small, and a node's test is widened by its largest sphere, so a leaf mixing them was read by every tile the wide one reaches (by Morton code alone, the kilometre sheet's cuts read 2,355 clusters; with leaves of eight by class first 2,214; of four, 1,359). Leaves of four trade the tree's bytes against the reads: a leaf is read whole when its box, widened by its largest sphere, reaches the tile, and the sheet's clusters are 60 to 80 m across against a tile's 34 with its skirt.

**After** (the same cases, `msvc-debug`, counts):

| The sheet | Read, W272's cut | Read, the tree | Reach their tile | Selected |
|---|---:|---:|---:|---:|
| W272's kilometre, 10 m squares (1,515 clusters) | 13,635 | 1,359 | 510 | 82 |
| turned and stretched (W275) | 13,635 | 2,022 | 776 | 130 |
| stretched to 30 km | 13,635 | 1,008 | 390 | 54 |
| two kilometres, 10 m squares (6,177 clusters) | 55,593 | 1,617 | 504 | 86 |
| 2 m squares, a kilometre (38,878 clusters; `msvc-release`) | 349,902 | 2,851 | 1,453 | 397 |
| 2 m squares, two kilometres (154,565 clusters) | 1,391,085 | 3,495 | 1,509 | 379 |

A cut reads 2 to 3.2 clusters for each that reaches its tile, and a mesh four times the area costs its tile's cut about what the kilometre's does (at a city's density 3,495 against 2,851, the tree a level deeper), where it cost four times as much.

**Timed** (`bench/scene_collision_bench.cpp`, `msvc-release`, the base's cut and the tree's built side by side and run interleaved three times, 2026-12-05). `scene_collision.cut_sheet.1km` and `.2km` time the ring's fill of the drop on the sheet alone at a city's density, 2 m squares, the nine cuts and their shapes, items the clusters the cuts read; `scene_collision.landing_kilometre` is W272's drop on the kilometre sheet in 10 m squares under the block. Medians, before / after, rounds one to three:

| Row | W272's cut | The tree |
|---|---|---|
| `cut_sheet.1km` (38,878 clusters) | 9.47, 10.67, 8.94 ms | 7.89, 5.89, 5.91 ms |
| `cut_sheet.2km` (154,565 clusters) | 26.46, 24.35, 23.82 ms | 6.61, 6.77, 6.86 ms |
| `landing_kilometre` | 87.6, 86.5, 94.6 ms | 87.8, 86.6, 93.9 ms |

Not a quiet machine: other processes took 37.6 to 100 % of the CPU by the harness's records at each run's start and end (38.5 to 80.1 % on the before side, 37.6 to 100 % on the after side, so the tree's side ran on the busier half and the pair, if anything, understates it), and the GPU lock was held by other device runs and frame budgets throughout, so these are upper bounds and the pair is what they say, not the milliseconds. The reading was about a third of the kilometre's fill at a city's density and three quarters of the two-kilometre's; with the tree the fill costs what the selected clusters' triangles and their shapes cost, and a mesh four times the area costs its tile about the same. On W272's sheet, where the reading was 13,635 spheres, it was never the drop's cost, and the landing is unchanged.

**What the tree adds to `create`** is its build, once a cut mesh (the pair above pauses its timing round `create`, so it leaves this out), on the thread that loads the scene; `scene_collision.tree_sheet.1km` and `.2km` time it alone over the same sheets' copies (`msvc-release`, three runs, 2026-12-06): 4.75, 5.01 and 5.44 ms over the kilometre's 38,878 clusters, 30.34, 26.86 and 27.17 ms over the two kilometres' 154,565, about 0.12 to 0.2 µs a cluster, the sort the most of it. Other processes took 41.3 to 71.2 % of the CPU by the harness's records and the GPU lock was held by other device runs throughout, so these too are upper bounds. A city's ground of millions of clusters would cost its load some hundreds of milliseconds at that rate, once, against a tile's cut reading its share on every activation.

**What the tree keeps resident**, for the consumer's life beside the copy (`Stats::cluster_trees`, `cluster_tree_bytes`): 36 bytes a node (`ClusterTree::Node`, in the size table) and 4 an entry of its order, one a cluster. Halving to leaves of four makes between n/4 and n/2 leaves and one node fewer than twice the leaves, so a mesh of n copied clusters keeps between 22n and 40n bytes: the kilometre sheet's 1,515 clusters 42,888 bytes beside its copy's 2,505,940 (1.7 %), the two-kilometre sheet's 6,177 clusters 172,128 beside 8,002,596 (2.2 %), and at a city's density 1,185,220 bytes beside 45,816,256 a kilometre across and 4,669,016 beside 182,416,072 two across (2.6 %). Every copied cluster is at least 24 bytes of the copy (its record, before its points and triangles; 40 when this was measured), so the tree is bounded by the copy it indexes, and a mesh that is not cut has none. **Since W286 the tree also keeps its clusters' spheres**, 16 bytes a cluster the copy no longer holds, so these figures are 16n more for the tree and 16 a copied cluster of the scene less for the copy ([The sphere only where it is read](#the-sphere-only-where-it-is-read) has the two sheets measured again). Beside the trees the consumer keeps one `u32` for every mesh of the scene, cut or not (`cluster_tree_of_`, which mesh's tree), 4 bytes a mesh that `cluster_tree_bytes` does not count. What bounds it at all is the copy's own bound ([The collision's own copy](#the-collisions-own-copy)): the copy of a city's ground tens of kilometres across is still the mesh's whole, once.

**What holds it** (`tests/kilometre_mesh_tests.cpp`, no device). `scene_collision: a tile's cut reads its share of the mesh` counts, on the four sheets above, the clusters read against those that reach their tiles, holds the reads to six for each that reaches and the two-kilometre sheet's reads to under one and a half times the kilometre's, both bounds measured with room and not derived (on 2026-12-05 the most was 3.21 a reaching cluster, the two-kilometre sheet's, and the ratio 1.19); with the tree's use taken out of `add_clip_piece` it fails by its count, 13,635 read against a bound of 3,060 on the kilometre sheet and 55,593 against 3,024 on the two-kilometre one, while every case that compares only the output's bytes passes, since without the tree the cut is W272's. `scene_collision: a tile's cut is the triangles W272's cut kept, word for word` makes W272's cut itself, the test's own reading of it over every cluster of the copy, for every instance on every held tile — the sheet laid, turned and stretched, at 30 km, two kilometres across (its tree a level deeper), and tipped and mirrored (pitched 0.3 rad about x and turned about y, its x axis −1.25: the query's terms a turn about y leaves at zero), round the block, on tiles 400 m off it, at a corner of the sheet and on the middle of an edge, and the block's facades cut to their tiles with `clip_tiles` 1 — and holds every cut piece to it, vertex bits and indices, and no piece where it keeps nothing: 498 pieces on the first three sheets at two places, the same before the tree and after, and 972 since it was widened, still word for word (the case about 43 s in `msvc-debug` on 2026-12-06, about 29 s more than before it was widened, from its log's times on a loaded machine). `a NaN or an infinite centre changes no answer of the cluster tree` builds a tree directly over a grid of clusters with one NaN centre and one infinite one (the copy is built from what `geometry::build_cluster_lod` hands it, which sorts a NaN position rather than refusing it), and holds the tree's answer, filtered by the cut's test, to that test over every cluster on 98 tiles in two frames; a NaN reaches the order's 18-bit cells as cell 0, never an integer cast. `scene_collision: a tile's cut reads its share of a city's ground` is the counting at 2 m squares, behind `ENGINE_COLLISION_CITY_SHEET`, in `msvc-release`, run through CTest and its timeout once `engine_scene_collision_tests` is built: `$env:ENGINE_COLLISION_CITY_SHEET='1'; ctest --preset msvc-release -R '^scene_collision$'` (the part's 112 cases, this one among them, 58 s in `msvc-release` on 2026-12-06 on a loaded machine; the case alone about 16 s, and minutes in `msvc-debug`). The tree is built on the thread that calls `create` and only read after, and a cut's answer is a function of the tree and the tile, so the threads that build tiles ahead change no byte of it (W272's build-ahead case, `a scene whose only instance is cut builds its tiles ahead`, runs the cut on a worker). No derived form moved: the copy and its trees are built in memory at `create`, never written, so no version constant moved.

### A triangle has one tile

(2026-12-23, roadmap W286: what W272's read left owed.) **A triangle on a tile's edge was in both tiles' compounds.** W272's cut kept, in each tile, every triangle that reaches the tile or its metre of skirt, so a triangle within a metre of an edge was in two tiles' cuts and one near a corner in four. The walker's backend keeps **a contact for every triangle of every body within the capsule's reach** (its padding and its predictive distance, about a decimetre; [physics](physics.md#the-character), "A step's contacts"), sorts a step's contacts by body and then by the piece within the body, and stops collecting at 256: so one surface held twice is two contacts the solver sums, and a scene dense enough to pass the cap keeps whichever contacts the broad phase reached first, which is not a function of the world. (One a body **and piece**, not a body, as the row had it.)

**Measured first, on the tree before the mend** (`tests/cut_seam_tests.cpp`, `linux-clang-debug`, counts, which the machine does not move; `CharacterBody::contact_count`, added for it). A welded sheet 400 m across in 10 m squares, alone in its scene, cut within a millimetre so its proxy is its own triangles, the tiles' edges crossing its squares; a walker stepped 2,460 ticks at 240 Hz and 5 m/s across the edge x = 1056 and back, and along that edge over the corner where four tiles meet and back:

| the walk | held once (one body) | cut, before W286 | cut, now | whole in every tile (`clip_tiles` 0) |
|---|---|---|---|---|
| across the edge: contacts over the walk | 2,665 | 3,752 | 2,665 | 21,336 |
| the most in a step | 2 | 4 | 2 | 16 |
| steps with more than the one body's | 0 | 1,013 | 0 | 2,412 |
| along the edge: contacts over the walk | 2,731 | 7,638 | 2,731 | 16,840 |
| the most in a step | 2 | 8 | 2 | 16 |
| steps with more than the one body's | 0 | 2,419 | 0 | 2,419 |

The nine tiles round the corner held 288 triangles of the sheet, 88 of them a second, third or fourth copy; now 200 and no copy.

**The mend: a triangle no larger than `k_own_reach_m` is its centre's tile's alone** (`Config::own_reach_m`, 8 m; 0 is the rule before). In a tile's cut (`cut_proxy` with a `Clip`) a triangle whose three corners, at the instance's scale, are all within the reach of their centre is kept only where that centre stands in the tile, and only a larger one by W272's box. **It is a function of the triangle and the instance alone**: the centre and the distances are of the scaled points, the same floats in every tile's build, and the centre's tile is found from the instance's own place in f64 (its cell, plus the centre turned by its rotation), never in the asking tile's frame, where the same point rounds differently from two corners; the tile is the nearest millimetre's (`floor_tile`), so **a centre exactly on an edge is the tile's to its east or south**. Two tiles therefore never both keep a triangle and never both leave it. The triangles kept are still the whole proxy's, the same floats in the same order, welded the same way; `k_clip_tiles`, the skirt and what a tile-handed mesh or an instance that is not cut collides as are untouched.

**Why not every triangle, and what holds the owner.** With one copy, the tile under the walker no longer holds everything the walker can touch: a triangle underfoot may be its neighbour's. A triangle a walker can touch is within the skirt (1 m, W272's bound on the capsule's reach) of where it stands; its centre is within the reach of that; and the centre's tile's middle is within half a tile's diagonal of the centre. So the owner's middle is within `0.7072 * tile + 1 + own_reach_m` of the walker — 31.63 m at 32 m tiles and 8 m — and a ring holds every tile whose middle is within its radius ([world](world.md)): **a ring of one tile's radius or more holds the owner whenever the walker can touch the triangle.** The walk's ring is 1.5 tiles (`walk.collision.radius_tiles`), which wants the owner 16.4 m of the walker's travel before it is needed: at the ring's budget of two tiles a tick that is ticks, where a sprint covers 2 cm a tick. `create` holds the reach to what the ring it is told of gives (`Config::ring_radius_tiles`, or its build-ahead radius less one and never under half a tile, or 1.5 where a host says neither: `(radius - 0.7071) * tile - 1`, `Stats::own_reach_m`), down to none under 0.74 of a tile, so a host with a small ring gets the rule before W286 and no gap, if it says its ring, as engine-view always does: the reach follows from the walk's header. **A triangle larger than the reach stays in every tile it reaches**: a paved square's two triangles, or a flat mesh's coarse levels, tens of metres long, have a centre whose tile no walker near their far end holds, and a walker falling through the ground is worse than a contact met twice. 8 m takes the triangles of a 10 m square (7.45 m from centre to the far corner) and most of a mesh with relief at a walk's error; a ring of one tile's radius allows 8.37.

**What it does not guarantee.** A cast within the reach, and a sphere's radius, of the ring's rim can miss a triangle an unheld tile keeps, so over a cut mesh it is not `covered` there (`covers_segment`). Before W286 the tile under the walker alone held all the walker could touch of a cut mesh; now the tiles round it must be held too. A host that fills its ring at once at a drop (engine-view's walk does) and walks at a walker's speeds has them. A host that moves a character across the world with `teleport` and a budgeted ring has, for the ticks the ring takes to fill (five at two tiles a tick), a walker that may stand over a triangle whose tile is not made yet: before, it had that until its own tile was made, and now until the tiles round it are. [The walker held until its ring is built](#the-walker-held-not-the-frame) (`walk.collision.hold_s`, W200, off by default) is the mend for a build that is late, in a host that holds it; the ring's budget is the host's own, which fills its ring at once at a teleport, as engine-view does.

**What moved.** The walk over a cut mesh is not the same bits as before: the solver sums fewer contacts. On the seam walks the feet are at most 0.68 mm from the walk by the rule before, from the sheet held once and from it whole in every tile (the case holds each within W272's millimetre), and the same walk run twice is the same states. No pinned value in the tree moved: the module's three pins (a door's turn, a present-day box's walk, a module's answers) and the character's walk hash in [physics](physics.md#the-character) hold no cut mesh. No proxy's form on disk changed, so no derived version constant moved.

**The walk version moved with it** (2026-12-25): `view::k_walk_version` 4 to 6, and a walk that may hold 5 to 7 (`k_walk_version_held`; [the session format](apps.md#the-session-format)). A walk recorded before W286 (versions 4 and 5) is refused: over a cut mesh it would replay to another trajectory and hash without a word, and its header does not say whether its scene cuts one. The cut itself (W272, 2026-12-04) had moved the same walks' bits under version 3 and left the number, which should have moved then; version 4, nine days later, refuses those. **The rule before is `own_reach_m` = 0, in code alone**: engine-view has no flag, no tunable and no header field for it, so it cannot replay such a recording.

**Turned, stretched and mirrored** (W286, item 2). The same 400 m sheet placed with a turn of 30 degrees, an uneven stretch and its x axis negative, twice: stretched 0.8 by 0.6 (triangles within the reach) and 1.5 by 0.75 (15 by 7.5 m triangles, 10.3 m from centre to corner: past it). **What the cut does with a mirror**: an odd number of negative axes reverses every triangle's winding, and the cut puts it back (`cut_proxy`'s `mirrored`, the second and third corners exchanged) exactly as the whole proxy's cut does, since it is the same code with a `Clip`; the ownership test reads the scaled corners, sign and all, and the centre's tile through the instance's turn, so neither a turn nor a mirror is a case of its own. The case: the nine tiles' cuts hold exactly the whole proxy's triangles whose centre stands in the nine tiles (384 of them at 0.8 by 0.6, every one once; all 164 such at 1.5 by 0.75, among 346 held with 128 copies, which is the rule for a triangle past the reach), each with its corners in the whole proxy's order and none facing down; and a walk of 4,560 steps east, south and back north-west over three tile edges has its feet within 0.62 mm and 0.54 mm of the same walk on the sheet whole in every tile (W272's bound, a millimetre), the same states run twice, and under the reach the one body's contacts at every step.

**A sloped seam** (W286, item 3). The sheet rising 20 cm a metre (11.3 degrees), its squares sharing their corners, so the proxy's weld joins each triangle to its neighbours and a tile's cut ends in an **open edge** where the neighbours are another tile's: the backend meets an edge two triangles of one mesh share as a surface and an open one as an edge, which is where a walker could catch. Walked up across a tile's edge and down again, and along the edge over a corner and back, 2,460 steps each: the feet stay 6.3 to 7.7 mm over the sheet's own surface under them (the capsule's round bottom on the slope), **that stand-off changes by at most 0.69 mm in any step** (the case's bound is a millimetre; a step is 2 cm of ground and 4 mm of climb), and every step advances 0.95 to 1.00 of the walk's speed along its heading, so nothing is caught on, climbed or dropped through, in either direction; the feet are within 0.67 mm of the sheet held once. The seam is not invisible: held once the stand-off's largest change in a step is 0.24 mm across the edge and 0.004 mm along it, and cut it is 0.28 and 0.69 mm, the same by the rule before W286 (0.50 and 0.69), where the walker passes from one tile's body to the next. That is under every bound here and its cause is not found.

**Released and built again in a frame** (W286, item 4). A tile's cut is kept by the tiles that hold it and freed with the last, so a ring that lets a tile go and takes it again between two steps of the walker frees shapes the walker's last contacts still name. The case stands a walker on a tile's edge (four tiles held) and moves the ring away and back with no step between, sixty times: a tile east (two tiles let go and built again, two kept) and two kilometres off (all four). After every round the held tiles' pieces are the first build's bit for bit; the cuts resident, their triangles, the proxies' and compounds' bytes and the bodies, the consumer's and the physics world's, are what they were (4 cuts of 85 triangles, 2,024 and 320 bytes, 4 bodies), with 240 cuts built over the sixty rounds, exactly the tiles of the sheet taken; and the walker, stepped four ticks after each, has not moved (0 to the micron), is on the ground with the two contacts it had, and a ray down either side of the edge lands where it did. What the case cannot show is a read of freed memory that changes no answer: that is the sanitizer preset's.

**What is left of the row's first item**: an instance that is **not cut** — one reaching nine tiles or fewer — is still held whole by every tile it reaches, one shared shape in up to nine bodies, so a walker on it meets it once a held tile that reaches it (the table's last column; W272's walk was 0.35 mm from the cut one for that reason). It cannot be given to one tile: which of its tiles a ring holds is the walker's to say, not the mesh's. And a triangle past the reach is met once a tile it reaches. Neither passes the cap on any scene in the tree (`CharacterBody::contacts_capped` says when a step does); a body that is the instance's own, not a tile's, would end both, and is not built.

### The sphere only where it is read

(2026-12-23, roadmap W286, item 5.) W272 put a sphere round every copied cluster's points into the copy's cluster record (`ProxySource::Cluster`, 24 bytes to 40), for the cut to one tile of a wide mesh to test before it reads a triangle. Nothing else reads it: a whole proxy's cut tests no sphere, and the tiles an instance is binned on come from the scene's own clusters. So **every scene paid 16 bytes a copied cluster for a test only a cut mesh's tile runs**, and most scenes cut none.

**The record is 24 bytes again, and a cut mesh's spheres are its tree's** (`ProxySource::Sphere`, 16 bytes, both in the size table). `ProxySource::sphere(mesh, cluster)` makes one from the copy's points, the middle and half the diagonal of their box, which are the floats W272 stored (the same points in the same order through the same arithmetic); `ClusterTree::build` makes them for its mesh, keeps them (`spheres()`) and counts them in `bytes()`, so `Stats::cluster_tree_bytes` holds them; and a tile's cut reads the sphere of a cluster through `Clip::tree`. A mesh that is cut costs what it did, 16 bytes a cluster moved from the copy to its tree; a mesh that is not costs 16 a cluster less. `create` gains the pass over a cut mesh's copied points that the copy's build lost for every mesh.

**Measured** (`tests/cut_seam_tests.cpp`; `ProxySource::bytes` and `Stats::cluster_tree_bytes`, the module's own accounting, which is its vectors' capacities and equal under both Linux presets):

| scene | | before | after |
|---|---|---|---|
| the facade block, 576 copied clusters, none cut | the copy | 709,366 | **700,150** (−9,216) |
| | trees | 0 | 0 |
| the block and the kilometre sheet, 2,091 clusters, 1,515 of them the sheet's | the copy | 2,505,940 | 2,472,484 (−33,456) |
| | the sheet's tree | 42,888 | 67,128 (+24,240) |
| | together | 2,548,828 | **2,539,612** (−9,216, the block's) |
| the two-kilometre sheet's scene (`kilometre_mesh_tests.cpp`) | the copy | 8,002,596 | 7,894,548 |
| | its tree | 172,128 | 270,960 |

1.3 % of the block's copy: a cluster's points and triangles are most of it (1,216 bytes a cluster here), so this buys little. The cuts are unchanged: the nine tiles' cuts of each sheet read and select the clusters they did (1,359 read and 82 selected on the kilometre sheet), and W289's word-for-word case holds every cut piece to the reference's.

### What an activation costs

`Stats` splits an activation's wall time (2026-10-24, roadmap W70): `ground_sample_ns` (and its most once, `max_ground_sample_ns`) — the ground's heights asked of the tile source, or the provider's `grid`, on the tick; `placement_ns` — the placements gathered from their generators or bins, their proxies cut and built and the compound built, on the tick (since W71 zero for a tile whose build ahead did it; a build the tick ran itself counts here); `body_ns` — the heightfield shape, the compound adopted into the table, and the bodies the physics world made. A build's wait is `prefetch_wait_ns`, and the worker's own time `ahead_ground_ns` and `ahead_placement_ns`. engine-view's summary carries the totals and its frame records the frame's share ([apps](apps.md#walking), "The frame record's walk"). After a flight to the forest POC's summit, a first walking frame's 637.7 ms of activation was 636.8 ms of ground heights — the tile set reader's lock, held by the terrain's rebuild — and 0.9 ms of bodies ([the measurement](../experiments/walk-stalls-2026-10-24.md)).

## LOD policy and determinism stance

[ADR-0027](../adr/0027-additive-capabilities.md) asks for both, in writing.

**LOD.** Bodies exist only for the tiles of the walker's own ring — one ring of 1.5 tiles — so collision is LOD0 and nothing else, which is plan 05 §5.11's "bodies exist for LOD0/1 only" for static geometry; past the ring there is no body at all. Within it the proxy is the placement's own coarse level at a fixed error, not a distance-dependent one: a walker only ever touches what is within a metre of it.

**Determinism.** `k_determinism` = `hashed`. The bodies are a function of the ring's events, the scene and the numbers the host read once: the same ticks with the same walker make and let go of the same bodies in the same order, and the physics world gives them the same ids, which is what a replay needs (above). A generator's `tile` is itself a function of (entry, seed, tile, ground) ([scene_gen](scene_gen.md)). The one input from outside the tick is a moving ground's drawn time (above).

## Testing

`tools/dev.ps1 test -Filter scene_collision`: the cases above, all without a device; the erg's four where the terrain capability is linked. Where the tile-set capability is linked, `tests/tileset_ground_tests.cpp` walks on an authored ground: the `tiles` provider made through the registry from a built set, the set's own source handed to the collision as the renderer's is, the ring's heightfields the set's heights to the bit on their lattice and never outside the four points round a point between, and a character walked 10 s from a bowl's side across its floor and the tiles' shared edge with its feet within 10 cm of the set's surface (4.4 cm measured, the capsule over 3 cm of roughness at 50 cm; [tileset](tileset.md)). `tests/tile_mesh_tests.cpp` (R145; no device, 1.0 s together in a debug build) is a tile's own mesh: the fixture's rock a tile ([scene_gen](scene_gen.md#a-tiles-meshes)) built when the ring takes its tile and not before, a ray's hit on the dome's top, a capsule dropped onto it coming to rest 1.96 m up and one walked along the floor into it stopped at its edge, every proxy gone when the walker leaves and nothing alive once the consumer is; tiles handing one recipe sharing one proxy, and a rock wanted again read from the cache rather than built; and builds ahead that are never activated giving their proxies back. `tests/authored_mesh_tests.cpp` (W200; no device): a block of facades read whole, its proxies built on the tick and built ahead, and a walk into it the same either way ([A scene of authored meshes](#a-scene-of-authored-meshes)). `tests/kilometre_mesh_tests.cpp` (W272; no device): the same block over a sheet a kilometre across, cut to its tiles ([A mesh a kilometre across](#a-mesh-a-kilometre-across)), and since W275 over the sheet turned and stretched past 4,096 tiles and stretched to 30 km ([A mesh tens of kilometres across](#a-mesh-tens-of-kilometres-across)), and since W289 the clusters a tile's cut reads and its cut held word for word to W272's ([A tile's cut reads its share](#a-tiles-cut-reads-its-share)). `tools/dev.ps1 bench -Filter 'scene_collision.*'`: a ring change, a tick that changes nothing and a frame of moving sand (above), and since W200 one proxy by size (`proxy_build.11k`, `.46k`, `.185k`), the block's landing on the tick (`landing`), after a hover (`landing_ahead`), after a fast flight (`landing_flight`) and after one with the walker held (`landing_held`, whose `items` are the ticks held), and since W272 over a kilometre's sheet cut and whole (`landing_kilometre`, `.whole`), and since W289 the drop on the sheet alone at a city's density a kilometre and two across (`cut_sheet.1km`, `.2km`). engine-view's end-to-end walks ([apps](apps.md#walking)) are this consumer in its host.

## Not yet

- **The proxy cache of the scene's own meshes only grows** (a tile-handed mesh's proxy goes with its last tile: [A tile's meshes](#a-tiles-meshes)). A proxy is kept for the consumer's life, one per mesh and scale, and since W71 a build ahead caches the proxies of tiles the walker never takes too: after the POC's flight to the grove 238 proxies against 16, after its flight to the summit 504, about 1.6 KB a tree's trunk ([the measurement](../experiments/walk-stalls-2026-10-24.md#after-the-placements-were-built-ahead-too-w71)). A tree of a streamed forest is at its own scale, so the cache rarely shares one; letting go of a proxy no held tile and no pending build places — the backend's reference count says which — is the next step, done on the tick while no build runs. Since W200 the proxies within `walk.collision.proxy_ahead_m` of where the walker or the camera has been are built ahead too, so a walk's cache is the scene's meshes and scales within that radius of its path ([A scene of authored meshes](#a-scene-of-authored-meshes)).
- **The hold is off and unmeasured** ([The walker held, not the frame](#the-walker-held-not-the-frame)): a default needs its bench rows, a pair of flights and the owner's landing under it; and the waits it does not cover are listed there.
- **An instance that is not cut is met once a tile that holds it, and so is a triangle larger than `k_own_reach_m`** (W286, [A triangle has one tile](#a-triangle-has-one-tile), "What is left"): up to nine contacts for one surface, summed by the walker's solver, and past the backend's 256 hits a step not a function of the world. A body of the instance's own, held while any of its tiles is, is the mend.
- **A walker passing from one tile's cut to the next moves by up to 0.69 mm where the same surface held once moves it 0.004** (W286, [A triangle has one tile](#a-triangle-has-one-tile), "A sloped seam"): under the case's millimetre, the same before the ownership rule as after, and its cause not found. The cut's open edge, which the backend meets as an edge where a shared one is a surface, is the first thing to look at.
- **An instance says how it collides only as a box or none** (W206, [How an instance collides](#how-an-instance-collides)): a separate collision mesh of its own (a path beside its render mesh, as the Toronto session's gap also names) is not read, nor a hull; a proxy kept in the derived-data cache, a withdrawn job leaving the queue unpopped, and a weld by position are W206's other legs.
- **Nothing is built ahead under a time-lapse, or over a provider's own grid** ([The ground built ahead of the ring](#the-ground-built-ahead-of-the-ring)): the erg's ruins under moving dunes still gather, cut and build their placements on the activation's tick. Their shapes do not depend on the time, so they could; what keeps them on the tick is the ground a generator is handed, which a worker may read only where it is a tile source's.
- **The character rig's contribution** — bone capsules against the bodies, foot placement, footprints stamped into the sand's deformation — is a layer over the capsule and these bodies, not a change to them.
- **Streamed ground tiles are not used**: the ground's heights are the provider's, sampled here, not the world's ground consumer's tiles with their deformation overlays ([world](world.md#the-consumers)); a footprint in the overlay does not dent the collision yet.
- **Nothing falls or is pushed**: a door and a box prop that has moved are kinematic boxes, the rest static, and this world is never stepped.
- **The rings' and the tiles' finer drawn ground** (`--terrain-rings` or `--terrain-tiles`, 0.5 m round the camera) is followed in time but sampled at the collision's own spacing, so the drawn ground near the walker can be finer than the collision's: on the erg's tiles that is what the walker's 10 cm ground error is.
- **No overlap query or character-against-character** collision (physics.md, "What is not wrapped yet").

## Capability contract (ADR-0027)

This is a capability: it was added without editing `core/`, `foundation/`, the render graph, the scheduler, or another capability, and it can be removed from the build the same way. Outside its directory it added one read to `domain/physics` (`World::shape_memory`, what the backend holds for a shape, which its costs are reported in) beside the character this capability's host walks, and (2026-10-24, W71) the shapes a worker builds and the world's thread adopts (`BuiltShape`, `build_mesh`, `build_compound`, `adopt_shape`, [physics](physics.md#shapes-built-on-a-worker)), which nothing about this consumer is in.

| Registration point | This capability | Status |
|---|---|---|
| Capabilities it requires | `engine_capability_requires(scene_collision physics world)` | declared; off when either is off |
| Component and event types | none: nothing here is persistent; the bodies are rebuilt from the scene | not needed |
| Tick scheduler entry | none: the ring updates between ticks, as every world consumer's does (world.md, "Between ticks") | not needed |
| Render-graph passes | the collision draw, a frame pass at `SceneRenderer::add_frame_pass` registered only when a host asks for it ([Seeing the collision](#seeing-the-collision)) | done |
| Content-build derived step | none: a proxy is cut from the DAG the scene already loaded | not needed |
| Protocol methods | none: nothing over `render.*` walks yet | not yet |
| Tunables | `walk.collision.*` (above) | done |
| LOD policy | one ring round the walker; the proxy's fixed error | done |
| Determinism | `scene_collision::k_determinism` = `hashed` | done |
| Zero cost when unused | no linked code without it; a host that never walks makes no consumer, no physics world and no body | done |
| Tests and size table | `tests/scene_collision_tests.cpp`, `tests/time_lapse_tests.cpp`, `tests/far_forest_tests.cpp`, `tests/collision_draw_tests.cpp`, `tests/authored_mesh_tests.cpp`, `tests/kilometre_mesh_tests.cpp`, `tests/cut_seam_tests.cpp`, `tests/size_table.cpp` (`GroundTime` 32 bytes, `ClusterTree::Node` 36, `ProxySource::Sphere` 16) | done |
| Bench | `bench/scene_collision_bench.cpp`: `scene_collision.ring_change`, `.tick`, `.follow`, `.proxy_build.*`, `.landing`, `.landing_ahead`, `.landing_flight`, `.landing_kilometre`, `.landing_kilometre.whole`, `.cut_sheet.1km`, `.cut_sheet.2km`, `.tree_sheet.1km`, `.tree_sheet.2km` | done |
| Removal proof | `ENGINE_WITH_SCENE_COLLISION`, off in the minimal build | works |

**Removing it.** `cmake --preset msvc-minimal` (or `-DENGINE_WITH_SCENE_COLLISION=OFF`, or `-DENGINE_WITH_PHYSICS=OFF`) drops the module, its tests, and its bench; the module disappears from `build/<preset>/modules.json` and is listed there under `disabled_capabilities`, and engine-view's walker follows the ground ([apps](apps.md#walking)).
