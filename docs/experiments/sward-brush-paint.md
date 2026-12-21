# The sward painted by brush, its edge below the cell (G308)

2026-12-18, a design page: read from the source and from published field descriptions, nothing
built, nothing run. The owner walked the forest proof of concept's v84 on 2026-12-18 (its need 204,
marks 9 and 12) and said of the grass's edges that the square tiles look awkward, are "far too
regular shaped for nature", and that the answer may be how a paint tool paints grass in the editor,
"different brush shapes and sizes". This page says what a painted shape is, how a shared patch is
cut by one below its 1 m cell, what every coarser level draws of it, what it costs, and the stages.

It is its own page rather than a section of [grass sward](grass-sward.md) because that page is
1,700 lines of measured history at its structure ceiling, and this is a design that replaces three
of its mends (G278's coded line, G282's cover beneath, and with them G279, G280, G283 and G284) by
one mechanism; G285's count went to a page of its own for the same reason.

## What the sward does today (read)

All of it in `domain/flora/src/sward_placement.cpp`'s `tile`, the scene_gen seams it reads, and the
keep in the pool pass.

- **The paint is a raster.** The sward reads its palette layer's weight from the cooked mask level
  (`GroundMaskOps::tile`, `scene_gen::mask_sample`, `layer_density`), whose points are the world's
  lattice at `TerrainMasks.spacing_mm`, 250 to 4,000 mm. The level is composed by
  `domain/tileset/src/masks.cpp` (`make_field`, `evaluate`) from the priors, painted images, the
  index map and the regions, each over the last; a region (`TerrainMaskRegion`) is already a
  shape — a polygon or a circle, `feather_m` inward — evaluated by `signed_distance` and
  `inside_share` at each lattice point. So a shape exists in the scene file, but the sward sees it
  only as the lattice's bilinear samples.
- **One answer a cell.** Each 1 m (or 2 m) cell reads the mask at its centre and, in the inner
  ring, at nine points (`cell_paint`). An even cell draws the lowest class at or above its paint
  thinned by a five-bit share (`share_family`, `thinning_code`, G272). A cell the paint crosses is
  fit by `fit_edge` to one feathered line from a five-bit code (`scene_gen::edge_share`: two
  directions under four quarter turns, eight places, two amplitudes, a fixed 0.5 m feather over a
  fixed 1 m square), and where its far side is a thinner cover a second patch is placed beneath it
  (G282). The code rides in bits 2-7 of `Placement::handoff` and bits 10-15 of
  `gfx::InstanceDesc::band`, which is full (the record is 96 bytes, pinned).
- **The keep.** `deform.slang` collapses a part to its root when `field_part_kept`
  (`field_rest.slang`; since G285 the cull pass calls its slack form, `field_part_kept_within`) says its hashed order is past
  `handoff_keep`, whose density factor is `handoff_density_at(instance, blade.xz)`: the even share,
  or the coded line at the part's root in the patch's own frame. `gfx::handoff_density_at` is its
  CPU mirror.
- **The card does not follow.** `hand_off` gives the inner ring's card the free turn (G257), so its
  square is not the one the line was fit to, and it thins evenly to the line's mean over the
  square (G279). Ring 1's cards are past the pool's reach and keep the pick between classes,
  whole cells moved and freely turned (G275).
- **Exclusion clears whole cells.** A cell is skipped when its centre lies within an earlier
  placement's disc plus the cell's half-diagonal (`context.earlier`, `earlier.radius +
  .7071067811865476 * cell`) or when `Context::excluded_mm` says so at its centre. The earlier
  footprints are each placement's disc from its mesh's ground reach
  (`systems/world/src/placement_tiles.cpp`, the reader in `systems/renderer/src/scene.cpp`),
  followed by the shapes the earlier entries hand (a route's tread bands, a bridge's shapes; R144),
  and the sward reads every one of them by its `radius` alone, so a band reaches it as its bounding
  disc, half its length plus its half-width, and only the exclusion's footprint kind tests the
  exact shape, at the cell's centre; so a deadwood pile 2 by 3 m whose mesh reaches 1.8 m stands in a
  cleared disc about 2.5 m in radius drawn as whole squares (the reach an example, not read from
  the forest's pile). `Exclusion::footprint_distance_mm` exists for
  "a reader that wants a margin of its own past a shape", naming the sward, and nothing but its
  test calls it.

So the edge is resolved at three scales that are all the grid's: the mask's spacing, the cell's
nine points, and one line a cell. That is what the owner saw.

## What the real edges look like (cited)

| Edge | What is described | Source, and how far it was read | What the design takes |
|---|---|---|---|
| A trodden path | Footpaths carry a zonation across them: trampling-tolerant grasses (*Lolium perenne*, *Poa pratensis*) hold the margins, white clover only the outer zone | Bates, G.H. 1935, "The vegetation of footpaths, sidewalks, cart-tracks and gateways", *J. Ecol.* 23: 470-487, doi:10.2307/2256132 — **not read; the zonation from search summaries citing it**, and the margins' two grasses from the abstract of a 1938 *J. Ecol.* paper, Bates, G.H. 1938 (the author as the page's reader names it, not checked against the paper), "Life forms of pasture plants in relation to treading", which ascribes them to their buds lying below the surface | A path's edge is a band, not a line: the cover thins and shortens across it, and the class at the margin is a shorter, tougher one than the field's |
| A trodden path | Caespitose or matted graminoids are the most resistant to trampling and erect forbs the least; cover after trampling falls curvilinearly with passes | Cole, D.N. 1995, "Experimental trampling of vegetation. I/II", *J. Appl. Ecol.* 32: 203-214 and 215-224 — **abstracts only** (as on [trail-in-cover.md](trail-in-cover.md)) | The fringe keeps grass after the forbs have gone: a path brush lays a short sod's layer over its margin and soil in its tread |
| A wall's foot | Walls often carry a narrow corridor of vegetation at their base unlike the field's, because machinery cannot get close | Bunce, B. 2017, "The biodiversity of a dry-stone wall", ialeUK newsletter, autumn 2017 (iale.uk/node/8222) — **read**; no width given | Grass grows to the foot (W98's own need: it stood 1.6 m back); the footprint brush's margin is 0, its feather narrow, and a taller strip at the base is a second layer an author may lay |
| A wood's margin | Edge influence on ground vegetation in boreal forests is generally weak and reaches under 20 m | Harper, K.A. et al. 2015, *J. Ecol.* 103(3): 550-562, doi:10.1111/1365-2745.12398 — **abstract**; Harper et al. 2005, *Conserv. Biol.* 19(3): 768-782, cited for magnitude and distance following the contrast between the two sides, **not read** (its PDF did not decode here) | A wood's margin is a wide soft brush, metres to tens of metres, not an edge a cell wide |
| A wood's margin | A natural edge is graduated, tree and scrub density falling away from the canopy, laid out in irregular patterns and clumps rather than evenly | Forestry Commission (England), "Edge design for woodland integration, resilience and biodiversity", gov.uk guidance — **read**; no widths given | Every brush has a ragged outline as one of its controls, on by default; how ragged is authored, not measured |

**Not found** in what was read: the width of a path's trampled and transition zones in metres, the
width of a wall's basal strip, and any measure of how ragged a grassland edge is (a fractal
dimension or an amplitude against a wavelength). The brushes' defaults below are therefore
authoring choices, said as choices. A grounding of the path's cross-section (the trail-corridor surveys the searches named, which
sample a path's tread, its transition and the undisturbed sward on transects across it) is owed
before a path brush's defaults are pinned.

## What a painted shape is in a scene file

A shape is vector data in the mask's inputs, so the far ground, the cell's class and the blades all
read one source. `TerrainMasks` gains a list after `regions`:

```
/// A brush's stroke (G308): a line of dabs laying `material` at `strength` over what is below,
/// after the regions, in the list's order. Each a stroke over the last.
struct TerrainMaskStroke @version(1) {
  material: string            // the palette layer it lays (a sward's layer: its density)
  mode: TerrainStrokeMode = Lay   // Lay: towards `strength`; Remove: the layer's weight scaled down
  points: worldpos[]          // the brush's path, x and z (y not read); one point is a dab
  radius_m: f32[]             // the brush's radius at each point, or one for all
  hardness: f32 = 0.5         // the solid core's share of the radius; the rest a smoothstep
  strength: f32 = 1           // the weight it lays at its core, [0, 1]
  ragged_m: f32 = 0.1         // the outline's wander, metres (0: a clean outline)
  ragged_scale_m: f32 = 0.5   // the wander's wavelength along the outline
  seed: u32 = 0
}
```

- **Round** is the stroke itself: a chain of capsules (the segments with the radius interpolated
  along each), its coverage `smoothstep` from the radius to `hardness` times it, the outline moved
  by a deterministic value noise of the arc length (`engine::det`, so the bytes are a toolchain's
  own nowhere). One point is a dab, a soft round.
- **A traced outline** is a region (`TerrainMaskRegion`'s polygon and feather), which exists; it
  gains `ragged_m` and `ragged_scale_m` with the same meaning, default 0, so every existing region
  is the bytes it was.
- **A thing's own footprint** is not written into the file: it is the placement's shape, handed to
  the sward as today's footprints are (below, "An exclusion that is a shape").

The editor writes a stroke decimated to a centimetre (Douglas, D.H. and Peucker, T.K. 1973,
*Cartographica* 10(2): 112-122, the line simplification every editor uses), so a brushed 20 m
stroke is a few tens of points. **A stroke's bytes, estimated**: about 120 bytes of fields and 30
a point as JSON at millimetre precision, so 0.4 to 1.5 kB a stroke and 100 to 400 kB for a meadow
of 300 strokes — the order of the 8-bit paint image a 512 m map takes at 0.5 m. The mask level is
derived data keyed by its inputs (`mask_key`), so a stroke changes the level's key and nothing is
committed but the record.

**Strokes are box-filtered into the lattice.** `evaluate` samples a region at the lattice point;
a stroke is averaged over the point's square instead (4 x 4 sub-samples), so a path narrower than
the spacing lightens the far ground by its coverage and does not vanish or alias between points.
Regions stay point-sampled, as they are.

## How a shared patch is cut below the cell

**The paint block.** Where the pool poses a patch, each cell whose paint is not even across it
carries a small block of shares: 8 x 8 bytes over the patch's own square in **the patch's own
frame** (its mesh space), each texel `paint / class`, the share of the instance's class that the
paint there asks for, read on the CPU at the tile build from the composite at that texel's world
point (the texel's centre through the placement's turn, tilt and place). A header names the
square's half-extent and the texels a side, so a 2 m cell is 16 x 16 at the same 12.5 cm pitch and
any asset can carry a block (G280's fixed square goes). 8 bytes of header and 64 of texels: 72
bytes an instance.

- **The read.** The composite at a point is what `mask_point` (`domain/tileset/masks.h`) computes
  for tests: the priors and painted images bilinearly at their own resolution, the regions' and
  strokes' shapes exactly. The sward gets it through a fourth op of `GroundMaskOps`, a point read
  over a `Field` the provider holds, so the vector shapes are resolved at the texel and not at the
  lattice. A cell is uneven where any of its texels differs from their mean by more than one step
  of 255.
- **The class.** An uneven cell draws the class at its densest texel (as G278 does at its densest
  of nine) and its texels are that class's shares, so a cell from bare to full and a cell from
  the blob's 42 of 255 to full are one patch each: no cover beneath (G282), no amplitude rounding
  (G284), any corner (G283).
- **The keep.** `handoff_density_at` gains a third form: with a block, the share at the part's root
  is the block's bilinear at `blade.xz`, clamped to the block's own texels (a root never leaves its
  cell, flora.md), times the rest of `handoff_keep`'s product as now. `gfx::paint_block_share` is
  its CPU mirror, operation for operation, as `gfx::handoff_density_at` is today's. The order is
  the hand-off's, so the kept parts stay a nested set and a part goes whole.
- **The card lays it too.** The inner ring's card gets its own block in its own frame (the free
  turn), so its bake groups (16 a square metre) keep by their place across the paint: G279 closes
  with no word of the record spent.
- **Where the block rides.** Not in `InstanceDesc`, which is full. A deformed instance has a
  `DeformDesc` entry the pool pass reads, and the scene-wide arrays only the pool reads ride in
  `DeformParams` (cluster_cull.h says why). But `DeformParams` is at its push block's 128-byte
  limit (`cluster_cull.h`, `static_assert(sizeof(DeformParams) == 128)`;
  `domain/gfx/tests/size_table.cpp`: "the next address this pass needs goes behind one of these"),
  and `DeformDesc`'s last pad word went to `first_part`, so the table — a `u32` per deform entry
  giving its block's offset in a scene-wide block pool, 0 for none — rides behind one indirection
  the pass reads once a workgroup, as the morph stream's six addresses ride behind
  `DeformParams::morph`: a seventh address in `MorphParams` (48 to 56 bytes) or a block of its own
  in place of one of the existing addresses, chosen at stage 2; `CullParams`, which is addressed
  and not pushed, gains it as a field. A thinned cell's block bit replaces today's edge bit in the band word (`k_band_edge`),
  whose five code bits are then unused for that instance. Read, not confirmed: that every
  field-kind instance the pool poses has its own deform entry (gpu_scene.cpp keeps one
  `deform_descs_` entry a deformed instance), and whether a ring-1 card has one at all.
- **Patches stay shared.** The mesh is the class's, one for every cell; what is per cell is 72
  bytes of data, uploaded with the tile.

**Why a block and not the alternatives.**

| Route | For | Against |
|---|---|---|
| More bits in the record | no new table | `InstanceDesc` is full at 96 bytes and pinned; one line of five bits is what G278 has |
| A world-space paint window round the eye (as the trail field, W222) | one texture, one tap | sized by area and not by edges; needs each instance's sward layer, which nothing on the card names; stops at the window's edge, short of ring 1 |
| The strokes on the GPU, evaluated at each root | exact, the bytes the strokes' | the cost grows with the brushing (a meadow of overlapping dabs is dozens of shapes a bin), and every reader — pool, cull, the CPU mirror — needs the composite's whole rule |
| A mesh cut per cell | exact | what the row forbids: patches stop being shared |
| **A block per uneven instance** | bytes in proportion to edge length; one bilinear a vertex; any brush complexity paid once at the tile build; the CPU decides, the GPU reads | 12.5 cm texels round a corner sharper than that (a brush's own feather is usually wider); the tile build does the composite 64 times an uneven cell |

## What each coarser level draws of an edge finer than it

The rule that keeps an edge in place: **every level draws the paint's own mean over its own
footprint**, from the same composite, so a hand-off changes how sharp the edge is and never where
it is.

| Level | Where (3840 x 2160, 55 degree view) | Its footprint | What it draws of the edge |
|---|---|---|---|
| near blades | to the coarse switch, 24.75 to 25.5 m (G236) | a blade's root, about 2.7 cm between crowns | the block at the root, so the edge at the block's 12.5 cm with the blades dithered by their hash across the feather |
| coarse ribbons | to the hand-off band | the same parts (a coarse blade reuses its near blade's part) | the same keep at the same roots: no change at H1 |
| the inner ring's card | the band, 21 to 29 m, and past it in the ring | a bake group, 0.25 m | its own block at the group's place: the edge at 0.25 m, at about 83 px a metre at 25 m |
| ring 1's card | past the inner ring | a whole cell today | **posed where the cell is uneven** (below), its block as the inner ring's card's; elsewhere the pick, as now (G275's) |
| the ground's layer | everywhere under the grass, alone past ring 1 | the mask's spacing (0.5 m on the walked meadow) | the strokes' box-filtered coverage, bilinear: the edge at the spacing, its mean the paint's |

Across each switch the drawn cover over any square at least the coarser level's footprint is the
same expectation, so the 50 % line stands where the paint's does to within the coarser footprint
(0.125, 0.25, then the spacing). A view from 98 m up sees the inner ring's and ring 1's cards and
the ground's layer: the edge there is 0.25 m wide steps of a ragged line at about 21 px a metre
(2,074 / d px a metre at 4K under that view), where today it is 1 m cells.

**Where the blades stop and the ground goes on.** Inside the near band the blades' edge is the
block's 12.5 cm, while the ground's layer beneath them is the strokes' box-filtered coverage at the
mask's spacing, a ramp about two lattice steps wide (1 m on the walked meadow): beside a 15 to
25 cm brushed edge a walker would see the grass layer's colour run past the last blade onto the
path, or bare soil under the edge's last blades. Stage 3 decides which of these the near ground
does — reads the same composite at the block's pitch where a sward's block exists, or keeps the
lattice and lets the edge's blades overhang its ramp — and the stage-2 and stage-3 pictures of the
forest's mark 9 are judged beside photographs of a trodden path's margin, a wall's foot and a
wood's edge taken from a standing eye at 2 to 10 m.

**Ring 1's uneven cells are posed.** Ring 1's card is past the pool's reach, so to lay a block it
has to be posed: its parts collapse to their roots by the block, and it is built into the frame's
cluster structures from the pool. A ring-1 card is 3 clusters (G236). At the walked meadow's
measured 20.5 ns of `clas` a cluster built (4.846 ms over 236,247 clusters, G285's table), 1,000
uneven ring-1 cells in view is 3,000 clusters and about 0.06 ms, plus their pool blocks — **an
estimate**, and only if those cards are not already built every frame. The alternative that needs
no pose — a card variant clustered by bake group (16 clusters, one variant a class, shared) with a
16-bit mask of groups in the band word's bits that a role-less instance leaves free, dropped by the
cull — costs 13 more pairs every uneven cell and meets the static structures a rigid form is
traced against (renderer.md: a static structure is built whole), so a dropped group would still be
hit by a primary ray; it is the fallback if the pose's cost is over a line. Which ring-1 cards are
static is not read.

**The pose's worst case, estimated.** The count is bounded by the edge in view, not by an example:
about 1.8 uneven cells a metre of edge (below, "Resident"), so a ring-1 card count of 1.8 × L for
L metres of painted edge between the inner ring and about 80 m. A densely brushed meadow with 2 km
of edge in that band is about 3,600 posed cards: 10,800 clusters, about 0.22 ms of `clas` at the
measured 20.5 ns a cluster, and in the pool pass 192 vertices a card (16 bake groups of 12
vertices, G236's card) — about 690,000 posed vertices and their pool blocks, on top of the near
band's. How the pool's budget treats them is stage 5's to settle: a cluster the budget has no room
for draws its rest pose (`gfx::k_no_pool_slot`), which for a posed card is the whole card, so
under pressure the edge falls back to whole cells and never to a hole; whether posed cards take
their room after the near band's patches (the near edge first) or share it is chosen there, and
the count above is what it is sized against. None of these numbers is measured.

## An exclusion that is a shape

- **Against the shape, not the disc.** The cell's test against `context.earlier` takes each
  footprint's shape (`Footprint::edge_m`, the polygon or band W98 built) instead of
  `radius + 0.707 cell`. A cell wholly inside (its centre deeper than the half-diagonal) is
  skipped; a cell the outline's falloff reaches is uneven, and its block's texels are multiplied
  by the footprint's falloff, `smoothstep(margin, margin + feather, edge_m)`. The scene's own
  shaped footprints come through `Exclusion::footprint_distance_mm`, which exists for this. So a
  log pile stands in grass that reaches its outline, ragged at the block's pitch, and not in a
  square.
- **The entry says how grass meets a thing.** `SwardPlacements` gains `footprint_margin_m` (0,
  to the foot), `footprint_feather_m` (0.15) and `footprint_ragged_m` (0.05), authored defaults
  from the wall's and the pile's readings above, not measured.
- **A thing's own outline.** A placement's own footprint is a disc from its mesh's ground reach today; a pile's disc
  is round and larger than the pile. A mesh's ground outline — the convex hull of its vertices
  within a contact height of its base, simplified to at most 16 points — is computed by the content
  build and kept in the container as a new section kind (`cluster_file.h`, append-only), and the
  host hands it, turned by the placement, as a polygon footprint (`placement_tiles.cpp`, the
  renderer's reader). A mesh with no section keeps its disc.

## What it costs (estimates, nothing measured)

| Where | Today | With blocks |
|---|---|---|
| a cell the paint crosses, on the CPU at the tile build | `cell_paint` (9 samples) and `fit_edge` (4 turns x 16 shapes x 64 points, 4,096 `edge_share` calls) | 64 composite reads; about the same order, more where many strokes overlap a cell |
| a vertex of an uneven instance, in the pool pass and the cull's keep | `edge_share`: about a dozen operations | two 16-bit loads and a clamped bilinear: about twenty operations |
| a blade | the same, times its vertices (5 to 7 at the near rung) | the same, times its vertices |
| instances | an edge cell over a thinner cover is two patches (G282: 60 more on the walked meadow's view) | one |
| a footprint in the near band | a disc of whole cells cleared | about 1.3 cells a metre of outline drawn as uneven patches: for a 2 by 3 m pile some 12 cells, each about 33 drawn clusters, about 10 us of `clas` if all are drawn (less with G285's cut, which drops the clusters whose parts are all inside) |
| the frame, walked meadow, 3840 x 2160, traced primaries and shadows with the bounce | 16.7 ms (G282's table) | about the same: the pool and cull terms rise by under 0.03 ms on under a tenth of their vertices, the covers beneath go (-0.46 % pairs); under the 0.16 ms spread between flights of one binary |
| a scene with fifty footprints near the eye | | up to about +0.5 ms of `clas` before G285's cut |

**Resident.** About 1.8 uneven cells a metre of edge with a half-metre feather (a line crosses
4/π cells a metre on a unit grid, and its ramp adds its width); a kilometre of edge in the inner
ring is about 1,800 cells, two blocks each (near form and card), 260 kB; ring 1's posed cards one
block each. Under a megabyte for a world painted as densely as the walked meadow, against 0 today.
The composite's `Field` is held by the mask provider while tiles build: the strokes' own bytes.

## What it changes that is pinned (decisions to be made)

- `schemas/scene.schema`'s `TerrainMasks` and `TerrainMaskRegion` (both `@version(1)`) gain
  `strokes` and `ragged_m`/`ragged_scale_m`, and `domain/flora/schemas/flora.schema`'s
  `SwardPlacements` (`@version(4)`) gains `paint_blocks` and the three footprint fields: each a
  version bump with `@since` and `@additive` (schemas/README.md). `mask_key` hashes the whole
  `TerrainMasks` JSON, so whether the new defaults change every existing scene's mask level key
  (every level rebuilt once) and whether `k_mask_version` (4) moves is decided at stage 3.
- The ground outline is a new section kind in `cluster_file.h` (append-only): whether
  `k_cluster_cache_version` (16) moves so cached containers gain it, or a cached container without
  it keeps its disc until rebuilt, and whether `determinism_tests.cpp`'s pinned hashes move, is
  decided at stage 4.
- `gfx::InstanceDesc::band` bit 10 changes meaning from the coded edge to "a block is present"
  (and bits 11-15 go unused for that instance) in `cluster_cull.h`, `scene.slang` and
  `flora_motion.h` alike; the fallback's 16-bit group mask would take a role-less instance's bits
  16-31. `CullParams` (1,904 bytes) and `DeformParams`' indirection move size-table entries, each
  with its reason.

## The stages, a night each

1. **The block on the CPU, behind `SwardPlacements.paint_blocks` (off).** The composite's point
   read (`GroundMaskOps`), the block filled at the tile build, the class at the densest texel,
   `gfx::paint_block_share`; G278's edge and G282's cover untouched while the switch is off. Held
   by `sward_tests.cpp`: G278's line case and G282's step case laid against the paint 16 x 16 a cell
   (today 0.108 and 0.074 mean distance), the drawn density's 1 m harmonic along a diagonal edge
   against G278's, the blocks' bytes equal on MSVC, Clang and GCC. The bounds are set after the
   result, between the two states.
2. **The renderer reads it.** The block pool, its address behind `DeformParams`' indirection and
   in `CullParams`, the third
   form of `handoff_density_at` in `scene.slang` and its mirror; the inner ring's card with its own
   block; `handoff_tests.cpp`'s device case by the line's place, not only its side. The walked
   meadow flown A B B A against main at the owner's settings; the forest's mark 9 drawn again.
3. **Strokes in the scene.** `TerrainMaskStroke` in `schemas/scene.schema`, `make_field` and
   `evaluate` with the box filter, `validate_mask_inputs`, `mask_key`; the regions' raggedness; a
   test scene of strokes; the far view's no-pop case in `sward_steps_tests.cpp`'s fixture with a
   painted stroke across the strips, the 50 % line on either side of each hand-off within the
   coarser footprint.
4. **Footprints as shapes for the sward.** `context.earlier`'s shapes and
   `footprint_distance_mm` read per texel, the three entry fields, the ground outline's section and
   the host's polygon; the forest's mark 12 (the deadwood pile) drawn again.
5. **Ring 1's uneven cells posed**, with the count of ring-1 cards that are static read first, the
   `clas` term flown before and after from the forest's high stand (its need 197's view).
6. **The editor's brush**, on W66's (whose brush is not built): a paint tool in engine-editor's
   shell with size, hardness, strength, raggedness, lay and remove, a stroke one `doc.apply` with
   its attribution and its undo, the touched mask tiles and sward tiles rebuilt, the rebuild's
   latency measured from the stroke's end to the picture.

Acceptance is the row's: the forest's two marks with no step at the grid's pitch along an edge and
no square round the pile, a far view whose edge does not move between levels, the frame's cost
before and after at 3840 x 2160 traced, and the scene's bytes.

### Stage 1 as built (2026-12-19)

`SwardPlacements.paint_blocks` (v5, off) turns it on. A shared cell reads its paint at
`scene_gen::k_paint_block_pitch_m` texels: 8 x 8 a 1 m cell, 16 x 16 a 2 m one
(`k_paint_block_max_side`). It reads them through the level's point read where its provider has
one (`GroundMaskOps::point`, a fourth op, optional and null). Otherwise it reads the mask tile's
bilinear, as G278's nine are read. The cell's density is the texels' mean.

A cell is uneven where a texel is more than one step of 255 from that mean. An uneven cell draws
the class at its densest texel, unthinned. It hands a `scene_gen::PaintBlock`, that class's share
at each texel in the patch's own frame, turned with its quarter turn. G278's line is not fit and
G282's cover is not placed. The inner ring's card thins evenly to the block's mean.

The blocks ride beside the instances in `Placements::blocks`, keyed by the instance's place in the
list, because `Placement` is full at 72 bytes. `scene_gen::paint_block_share` is the CPU's bilinear
over the texel centres, clamped to the block. Its `gfx` mirror is stage 2's.

Only a tile call hands blocks. The whole read outside a streamed world (the generator's `expand`)
appends each tile's instances and carries no block until stage 2 gives the blocks a reader (said
2026-12-20; stage 2 carries them, below).

At stage 1 no renderer read a block. With the switch on, an uneven cell would have drawn its class
over the whole patch, so the switch stayed off; stage 2's reasons for keeping it off are below.

The page's answered defaults belong to the later stages, which build the strokes and the cards.
Those defaults are a painted edge that fades over 25 cm with the ragged outline on, and the ragged
edge kept on the cards from about 30 m to 80 m.

`sward_tests.cpp` holds the stage's three cases (G308). The first reads the share. The second
measures a straight painted line against the patches laid by blocks, read from the lattice and
from an exact point read, beside G278's. The third is G282's step between two covers as one patch
and its block.

Measured on MSVC, 2026-12-19, 16 x 16 samples a cell:

| Case | Today's mend | With blocks |
|---|---|---|
| The line, mean distance from the lattice's paint | G278's coded line 0.108 (even 0.197) | 0.0046, 103 blocks over 101 crossed cells |
| The line, mean distance from the line itself | the lattice's block 0.247 | the point read's block 0.035 |
| The step, mean distance from the paint | G282's edge and cover 0.074 (even 0.185) | 0.0060, 36 blocks over 36 border cells, none under the floor |

The second row is the point read's reason. A block read from the lattice lays the lattice's ramp,
a metre wide on this mask.

Still owed:

- the tile set's point op, which the strokes need;
- a 2 m cell's case;
- the drawn density's 1 m harmonic;
- the blocks' bytes held equal across the three compilers.

### Stage 2 as built

2026-12-20: the renderer reads a block, for a scene read whole. Still behind `paint_blocks`, off.

**Where the block rides.** The page left two places open: a seventh address in `MorphParams`, or a
block of its own. Neither was needed. A field mesh's deform record (`k_deform_flora_field`) carries
no morph channel, so its `DeformDesc::weights` word is free, and both readers already hold the
record: the pool pass poses from it, and the cull's keep (G285) reads the same records through
`CullParams::field_deform`. So the scene's blocks are one buffer, the **paint pool**, and its
address is written into every field record's `weights`. `CullParams`, `DeformParams`, `MorphParams`
and `InstanceDesc` are unchanged. The morph setup (`GpuScene::create_morph`) and the per-frame
deform table, which write every record's morph weights, skip field records, so the address is never
overwritten.

**The pool.** A word of count, then a word an instance (0, or the word offset of its block), then
the blocks: the side, the half-extent's bits, and the shares four to a word
(`renderer::paint_pool_words`). The pool is indexed by the instance's place in the scene, which the
pool pass has from its visible entry and the cull from its pair. `gfx::paint_pool_share` is its CPU
mirror and equals `scene_gen::paint_block_share` to the bit (`handoff_tests.cpp`).

**The keep.** `field_part_density` (field_rest.slang) reads the block's share at a part's root
where the pool lays the instance one, and the band's share otherwise. Both `field_part_kept` (the
pool) and `field_part_kept_within` (the cull) take it, so the cull still drops only parts the pool
collapses. The bilinear adds about 24 ulps between the two pipelines, which the keep's slack covers
(the bound is in field_rest.slang).

**The band's code is the block's mean.** A patch with a block now carries the block's mean share
as its thinning code (one at least, short of the code that draws nothing). Stage 1 drew it
unthinned. The code is what a reader without the block draws:
- the resolve's canopy attenuation (`ResolveParams` was not this row's to change);
- the far field's rest test, which never rests a thinned patch, so a block's patch is always posed;
- a streamed tile, whose blocks have no pool yet.

So a block that has not reached the renderer degrades to its cell's even mean, and never to the
densest class drawn whole.

**The card's own block (G279 closed on the CPU).** In the inner ring, a block's card has a block of
its own, in its own frame (the free turn). Each texel is the near form's block read where that
texel's centre stands in the near form's frame, and the card's code is its own block's mean. The
cards' blocks follow every near form's, in the instances' order.

**The whole read carries blocks.** `expand` appends each tile's blocks, renamed by the patch's
place in the whole list (the second reader's finding on stage 1). The load renames them again by
the loaded instance, after the authored streaming's set and the content classes' omissions.

**Why the switch stays off.** The forest and the walked meadow are streamed. A streamed tile's
blocks reach no pool yet, so their uneven cells thin evenly to the mean, not along G278's coded
line. Switched on, a streamed meadow's edges would be coarser than today's.

**What is not built.**
- The tail's pool: a block per tail slot, written with the slot (`GpuScene`'s tail writes).
- The 25 cm fade and the ragged outline: the strokes' (stage 3). A block from the lattice lays the
  lattice's ramp.
- Ring 1's posed cards, 30 to 80 m: stage 5.
- The resolve's canopy read of the block.

**What holds it.**
- `handoff_tests.cpp`, no driver: the pool's share equals `scene_gen::paint_block_share` to the
  bit, for 8 x 8 and 16 x 16 blocks, and gives the band's share for an instance with no block, past
  the table, and with no pool.
- `handoff_tests.cpp`, with a driver: a block that is full past a line keeps the right half of the
  picture and drops the left. Turned half a turn, it keeps the other half. Its line moved by a
  quarter of the patch keeps less of the right. The same patch streamed (no pool) draws the even
  code's ids. Owed to the card.
- `sward_tests.cpp`, no driver: a block's patch carries its block's mean as its code, and each card
  texel lays the near block's share where the texel's centre stands, to within half a step of 255.

## For the owner

1. When grass is painted with a brush, how soft should its edge be by default? A 50 cm fade hides
   every trace of the 1 m grid from afar and reads like a worn margin. A 15 cm fade with ragged
   clumps reads up close like a cut or trodden edge, but from about 25 m it shows 25 cm steps
   sooner. Either costs the same. I recommend 25 cm with the ragged outline on; each brush keeps
   its own softness control.
2. Should the ragged painted edge be kept for grass from about 30 m out to about 80 m, where it is
   drawn as flat picture cards? Keeping it costs an estimated 0.06 ms a frame for every thousand
   edge squares in view, and that cost has not been measured. Without it, the edge goes back to
   1 m square steps beyond about 30 m, where a metre is still about 26 pixels wide on a 4K screen.
   I recommend keeping it.

**Answered (the owner, 2026-12-19).** Both as recommended: a painted edge fades over 25 cm with the ragged outline on by default, each brush keeping its own softness; and the ragged edge is kept on the cards from about 30 m to 80 m, its cost still to be measured.

## Not known, and what would settle it

- Whether a ring-1 card has a deform entry and whether it is drawn from a static structure:
  read `gpu_scene.cpp`'s deform entries and the static flag's setter, then count the walked
  meadow's ring-1 cards by kind in one `engine-view` record.
- The tile build's time for 64 composite reads a cell against `fit_edge`: `engine-content` or the
  sward's own case with a startup trace (`sward split`'s stages), on a tile of the walked meadow.
- The pool's and cull's added time on the GPU: one interleaved pair at the owner's settings with
  the zones on, after stage 2.
- The path's and the wall's widths in metres: a grounding read of the trail-corridor transect
  surveys and Bates (1935) in full, before the path brush's defaults are pinned.
