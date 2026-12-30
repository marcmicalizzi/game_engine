# A sward's own hand-off band, by its leaf's width (G246)

Roadmap G246, 2026-12-23; built on 2026-12-24, its cases passing with no driver. **Nothing here has
been drawn or looked at.** Every figure below is worked by hand from the code's own counts and is marked where it is a choice. No
frame time is claimed, and no picture has been taken; what would decide the default is the last
section.

The sward's blades hand over to its cards across one band of distance for every entry of a scene:
`renderer.flora.sward_near_m` and `sward_fade_m`, [21, 29) m by default (G136,
[the hand-off by distance](../subsystems/renderer.md#the-hand-off-by-distance)). A leaf 5 mm wide
stops covering a pixel at 10 m of a 2160-line picture, so a lawn draws ten to twenty metres of leaves
that no pixel holds one of. This row lets an entry say where its own blades end, and has it say so
**by size**: the distance is what the width, the lens and the picture's height make of it.

## The rule

A width `w` at a distance `d` covers `w · f / d` pixels, with `f = (H / 2) / tan(φ / 2)` for a picture
`H` pixels high and a vertical field of view `φ` (the frame's `LodView::proj_scale`, which the level of
detail is measured by too). An entry names `n`, the pixels its leaf is to cover at the band's centre:

    centre = w · f / n          band = [centre (1 − s / 2), centre (1 + s / 2))

`s` is the band's width as a share of its centre's distance. `H` is the output's height, which is the
picture's own at native resolution, where every figure here is worked. A frame reconstructed from fewer
lines keeps the output's band, so its blades run farther than `n` of the pixels it draws. Distance is
taken straight, not along the view's axis, as the hand-off measures it; at the edge of a wide picture a
leaf covers more pixels than the rule says, by the projection's stretch, so the rule is the picture's
centre's.

At `n = 1` and `s = 0.32`, worked for the two floors the engine draws a sward's leaf to
([8 mm, and 5 mm where the sward is short](sward-leaf-floor.md)) and the finest floor a recipe may
name (2.5 mm):

| Picture | `f` | 8 mm | 5 mm | 2.5 mm |
|---|---|---|---|---|
| 2160 lines, 55° | 2,074.7 | 16.6 m, [13.9, 19.3) | 10.4 m, [8.7, 12.0) | 5.2 m, [4.4, 6.0) |
| 2160 lines, 70° | 1,542.4 | 12.3 m, [10.4, 14.3) | 7.7 m, [6.5, 8.9) | 3.9 m, [3.2, 4.5) |
| 1080 lines, 55° | 1,037.3 | 8.3 m, [7.0, 9.6) | 5.2 m, [4.4, 6.0) | 2.6 m, [2.2, 3.0) |

By hand, the first row: tan 27.5° = 0.52057, 1080 / 0.52057 = 2,074.7, 0.008 × 2,074.7 = 16.60 m, and
16 % of it is 2.66 m either way. The second: tan 35° = 0.70021, 1080 / 0.70021 = 1,542.4. At `n = 0.5`
every distance doubles: 5 mm at 2160 lines and 55° is 20.7 m, [17.4, 24.1), and 8 mm is past the
session's band and keeps it.

The grass kinds page asked for a lawn's band at 6 to 8 m for a leaf of 2 to 4 mm
([the plan](grass-kinds.md#5-the-plan)). The rule gives those distances for the plant's own leaf (4 mm
at one pixel is 8.3 m); **the engine does not draw that leaf**. It draws a short sward's at 5 mm, and
the width that decides when a drawn leaf falls under a pixel is the drawn one.

## What an entry says

`engine.flora.SwardPlacements` gains three fields:

- **`handoff_leaf_px`** (0): `n`. 0 is the session's band, unchanged, and the two fields below then
  make no band and refuse nothing. 0.1 to 8 otherwise. (Since G366, 2026-12-30, `leaf_width_mm` is
  also said to the renderer as the blades' width, with a band or without:
  [the flutter eased](../subsystems/renderer.md#the-flutter-eased-with-a-blades-size).)
- **`leaf_width_mm`** (8): `w`, the width the entry's leaves are drawn at. 0.1 to 100. A cook writes it
  into its `provenance.json` as `drawn_leaf_width_mm`: the profile's mean width times what the floor
  widened it by, and the widest kind's where the recipe is a mix, so that no kind's mean leaf is handed
  over while it still covers more than `n` pixels. It is a field and not read from the mesh, because a
  mesh knows its vertices and not which of them span a leaf.
- **`handoff_fade`** (0.32): `s`, 0.05 to 1.

**Where the defaults come from.** 8 mm is the engine's drawn floor (`k_sward_leaf_floor_m` in
`domain/flora/include/domain/flora/sward.h`, the owner's,
[2026-12-15](sward-leaf-floor.md#the-owners-decision-8-mm)), a game's scale and not a grass's; no
species' width is used or needed. 0.32 is the session band's own share, 8 m at 25 (the defaults of
`sward_fade_m` and `sward_near_m` in `systems/renderer/src/flora_motion.cpp`), so an entry's band is as
steep for its distance as the one it replaces. One pixel, the value to try first, is only where a leaf
stops being resolved: it is **a starting value**, and whether the hand-over may come there, nearer or
farther is the pictures' to say. A species' own leaf, should an author want the plant's scale, is the
profile's range in `sward.cpp` with its sources; an entry whose recipe says `species_width`
gets it from its cook.

**It is a property of a mesh and names no kind of thing.** The generator turns the two sizes into
`scene_gen::HandoffBand` (`pixel_m = w / n`, `fade = s`) on the meshes it hands, near forms and cards
alike; the renderer reads that and knows nothing of leaves
([a band of a mesh's own](../subsystems/renderer.md#a-band-of-a-meshs-own)). Any generator that places
a thing as two forms may declare one: a reed bed by its stem, a heath by its twig.

## What it saves, in blades and triangles

The near form's share falls straight from 1 at `from` to 0 at `to`, so on level ground with a tile in
every direction the blades of a full circle are those of `π (to³ − from³) / (3 (to − from))` square
metres:

| Band | m² of blades round the eye | against the session's |
|---|---|---|
| the session's, [21, 29) | 1,980 | |
| 8 mm at one pixel, 2160 lines, 55° | 873 | −56 % |
| 8 mm, 70° | 482 | −76 % |
| 5 mm, 55° | 341 | −83 % |
| 5 mm, 70° | 188 | −91 % |
| 5 mm at half a pixel, 55° | 1,364 | −31 % |

By distance, for an entry at 5 mm and 55°: nothing is saved short of 8.7 m; from there to 12.0 m a
share rising from none to all of the blades; from 12.0 to 21 m all of them; from 21 to 29 m the share
the session's band still drew. An 8 mm entry's figures are 13.9, 19.3 and the same.

In a standing eye's view, with the lawn's own counts
([a lawn of several kinds](grass-kinds.md#9-a-lawn-of-several-kinds-g238): bluegrass 614 leaves, 3,610
near and 2,382 coarse triangles a square metre, Guelph's sunny mix 563, 3,271 and 2,145, a card patch
96) and that page's geometry (1.7 m, 85.5° across, the ground from 3.27 m, 0.746 (r₂² − r₁²) m²):

| Lawn at 5 mm, 2160 lines, 55° | Near rung | Coarse rung | Cards in their place | In view to 25 m |
|---|---|---|---|---|
| bluegrass, the session's band | 198 m², 0.71 M | 261 m², 0.62 M | | 1.34 M |
| bluegrass, its own at one pixel | 72 m², 0.26 M | none | 387 m², 0.04 M | 0.30 M |
| Guelph's, the session's band | 178 m², 0.58 M | 281 m², 0.60 M | | 1.18 M |
| Guelph's, its own at one pixel | 72 m², 0.24 M | none | 387 m², 0.04 M | 0.27 M |

The near rung ends at 16.6 m for a leaf of 4 mm (its coarse rung's error is a pixel there), so with a
band at 10.4 m the coarse rung is not reached at all, and of the near rung's leaves about 126 m² × 614
= 77,000 are no longer drawn. **These are triangles of the picture's cut, not a cost**: a swaying
sward's near pairs are also posed, clustered and built into the ray tracing chain every frame, and
its casters are the same cut's, so the frame pays for each more than once; how much is a flight's to
measure and is not known.

**What is not saved.** The near cells round the eye and the pairs the scene's buffers are sized for
stay the session band's ([limits](#what-it-does-not-do)), so this row frees triangles and the pool's
and the chain's work and no memory held by capacity.

## No pop and no hole

- **What stands past the band is what stands there today**: the entry's own card patch, fit to the near
  form's cover. Nothing new is drawn; it is drawn from nearer.
- **The hand-over is the tree's own.** Each patch near the eye is placed twice and the two forms keep
  complementary shares of its parts by one stable hash: the near form `(to − d) / (to − from)`, the card
  the rest ([renderer](../subsystems/renderer.md#the-hand-off-by-distance)). Both forms of a patch must
  read one band, or a ring of ground would have neither or both, so the declaration is made for every
  sward mesh of the entry in one place, the last step of opening it, and the cases hold that it is the
  same on all of them and on none of its community's plants, which have no role. A family drawn
  under two bands is two scene meshes, so two entries sharing a file cannot lend each other a band.
- **A short band is a steeper change**: the 5 mm entry hands over in 3.3 m of walking where the session
  takes 8. In distance's own terms (the share of a leaf's size on screen) the two are the same, which is
  why the width is a share.
- **It never ends past the session's band.** The cells of near forms the world hands and the inner ring
  a scene's author sized are sized by the session's end; a band past it would end the blades at a cell's
  edge. An entry whose size asks for more keeps the session's band to the bit.
- **The world's inner ring alone hands over.** A patch in an outer ring is a card with no role, and a
  scene read whole draws its near form with none; neither has a band to change.
- **The blade's own shade follows.** G245's vertex shade fades out by the start of the instance's band,
  which the resolve reads from the instance's record, so it ends at the entry's and not at the
  session's.

## Shadows and reflections

The cull pass drops a form past its side of the band before anything reads the cut, and the ray traced
shadows, the reflections and every rasterizer read that one cut; the band is in the instance's record
and there is no second copy to disagree with. So a shadow's blades and a reflection's end where the
picture's do. The one place the tree already departs from that stays: the nearest cascade casts the
sward at rest and draws both forms whole inside the band, so its shadow is doubled there; a band of 3.3
m doubles 3.3 m of it and not 8.

## Determinism

**No placement moves, with the setting on or off.** The declaration is made on the mesh list once the
entry is open; no cell, class, turn, lift, id or role reads it. The placement pins
(`determinism_tests.cpp`) hash the id, the mesh's place in the list and the position, so they hold
their values either way; a case places the same tile with and without a band in every ring and compares
every field. The band word itself is IEEE single arithmetic with no library call but the lens's
tangent, which the level of detail's scale already takes, and lives in the instance's record, never in
a cooked file: no container, cache key or cooked patch changes. A cook's `provenance.json` gains one
field.

## What an entry that names none pays

At open, one comparison of a float with zero. At load, one test of a float a mesh, and
`SceneData::handoff_bands` stays empty; an instance with a hand-off role then tests that the list is
empty and carries the session's word. In a frame, nothing: no pass, shader, constant or record is
touched. `handoff band: a scene that declares none is placed to the byte as it was` holds the records,
and the flora case the declarations.

## What it does not do

- **The band is the load's.** It is worked once, with the projection the load is given for its distance
  forms (`AuthoredStreaming::proj_scale`): engine-view gives the picture's height and its default lens
  of 55°. A window resized or a lens changed after the load does not move it. Under a wider lens the
  blades are then kept farther than one pixel asks, which costs and does not show; under a long lens
  they end early, which would show. A host that names no projection gets 1080 lines at 55°.
- **The near cells and the pair budget keep the session's reach**, so what they hold past the entry's
  band is held and not drawn.
- **A mesh handed with a tile** (a recipe the world builds as it streams) keeps the session's band; the
  sward's meshes are all resident. A recipe is one mesh whoever hands it, so entries that hand one
  recipe under two bands draw it in the first's; a file under two bands is two meshes.
- **It draws no denser lawn.** The other half of the row, single-triangle blades at a lawn's real leaf
  area near the eye, is not begun. This half is what makes room for it: at 13,000 single triangles a
  square metre the session's band holds about 26 million in a full circle, the 5 mm entry's 4.4
  million, and a 6 m reach fewer.
- **It says nothing of a leaf wider than its kind's mean**, which falls under the pixel a little past
  the band's centre.

## What decides the default

Pictures beside their counts, at native resolution, taken by someone with the card. The recipe is the
same scene and camera with `handoff_leaf_px` 0, 0.5, 1 and 2, every other setting equal:

1. **The lawn** (`content/test-scenes/lawn/`, `bluegrass` and `guelph-sun`), cooked with
   `tools/sward-cook.ps1 -Recipe <recipe> -HandoffLeafPx <n>`; and **the meadow** with its `dense`
   recipe at 8 mm. The cooked scene's inner ring must be 3 tiles of 16 m, not 2: at 2 it is sure to
   reach only 20.7 m, short of the session's 29, and the off side would be cut at a tile's edge.
2. **Eyes** at 1.7 m, 0.9 m and 0.4 m over the ground, each looking level and 15° down, at 3840 × 2160
   and 55°; the 1.7 m pair again at 70° and at 1920 × 1080.
3. **A walk** of 10 m at 1.65 m/s towards one marked patch, for the pop: frames every half metre as the
   patch crosses the band, and the same walk with the sun low behind it, when a card shows first.
4. **Beside each picture**: the drawn clusters and triangles of the frame, and the crop at the band's
   distance at one picture pixel to one screen pixel.

The question for whoever looks: at which `n` can the band's place be found in the picture without being
told where it is. The largest `n` at which it cannot is the default to propose, and the frame's time at
that `n` against 0 is what it is worth.

## Sources

None from outside the repository. The projection is a pinhole camera's; the leaf widths are the
engine's drawn floors ([sward-leaf-floor.md](sward-leaf-floor.md)); the patch counts are
[grass kinds, section 9](grass-kinds.md#9-a-lawn-of-several-kinds-g238)'s.
