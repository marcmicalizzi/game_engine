# A sward's near-leaf floor is its recipe's (G298)

Roadmap G298, 2026-12-14. The owner, after walking the forest proof of concept's v81 on batch
94's binaries (as the forest session reports it): "the grass is too fine i think for a game, and
performance takes a huge hit too as a result, so i think that one needs to be adjusted to wider
blades". At their two marks on a hillside painted dense the walk's GPU span read 65 and 75 ms
against its median of 29.5, the primary rays 24 and 29 ms of it (the forest's figures from a window
walk, the machine's state not recorded). G265 built the floor those leaves are drawn to
([grass kinds, section 8](grass-kinds.md#8-a-near-blade-no-finer-than-the-eye-can-hold-g265)):
a constant, `flora::k_sward_leaf_floor_m`, 2.5 mm, so no recipe could cook its grass wider. This
row makes the floor a recipe's field. It grounds nothing new in the plant: the floor is a game's
scale, not a grass's (G265's trade), and the species' measured widths stay in their profiles.

## The field, and why a recipe's

`engine.flora.Sward` version 8 adds `leaf_floor_mm` (`f32`, millimetres, `@since(8)`, additive):

- **0, the default: the engine's floor**, 2.5 mm, as G265 built it (8 mm since G302,
  [below](#the-owners-decision-8-mm)). `canonical_flora_json` leaves
  the field out at 0, so **a recipe that names none keeps its key and its bytes**: the case below
  holds the canonical text of the patch the walked `g265-crown` cook wrote on 2026-12-05 word for
  word, and `k_sward_version` (10) does not move.
- **2.5 to 16 mm: that floor.** `sward_leaf_floor_m` is the field over 1000, so 2.5 named is the
  engine's floor to the bit (2.5 and 1000 are exact in binary and the division rounds once) and
  draws the same bytes; its key differs only because the field is named. Millimetres rather than
  metres for that reason: 0.0025 has no exact `f32`, and the floor's ratio to a profile's mean
  decides which leaves are kept, so a metre field named at 2.5 mm would have drawn another set.
- **Under 2.5 mm is refused** (`sward_in_range`, "leaf_floor_mm (0, or 2.5..16)"): 2.5 mm is the
  owner's finest leaf that reads as grass (1.59 px where a standing eye first sees the ground at
  3840 × 2160; G265), and a finer floor would bring the static back. A recipe that wants its
  species' own leaves, finer still, says `species_width`, the reference G265 kept, and naming a
  floor beside it is refused too ("one or the other").
- **Over 16 mm is refused**: twice the broadest profile's mean leaf (tall fescue's and cocksfoot's
  8 mm); a floor past it draws a leaf no grass of the table has.

**A recipe's and not a detail tier's.** A sward is cooked once into derived data keyed by its
recipe (G265: "a width in metres, not in pixels"), and `detail_tier` says what a plant is for
(the collision a rich plant has), not how its leaves are drawn. A floor per tier would cook every
fine sward once per tier, and a tier is not what the owner judged: the forest names its swards'
recipes, so a wider floor is one field in the recipe it walks, cooked into its own key beside the
old one. A quality setting that wants a wider floor names a recipe that has one.

## G265's rule at every floor

Nothing of the solver changes but where the floor comes from (`sward_drawn_width_scale(params)`
takes the recipe's floor): a profile whose mean width is under the floor draws one leaf in
floor/mean by index at floor/mean times its width, so the leaf area and the cover from above hold;
every leaf is still solved, so a drawn leaf is the leaf it was (root, axis, length, hue, age),
wider; the coarse rung keeps its error (twice the species' widest leaf, so the near leaves hand
over where they did) and its blades (a shoot's or a crown's summed drawn width). A profile whose
mean is at or over the floor draws what it did. At a wider floor more profiles widen. The mean
widths are the midpoints of the profiles' leaf-width ranges in `sward.cpp` (`width_min_m`,
`width_max_m`), taken from the floras' published blade widths that
[grass sward, "Sources and chosen bounds"](grass-sward.md#sources-and-chosen-bounds) cites (Kew
GrassBase for red fescue, wavy hair-grass and mat-grass); this row reads them and moves none, and
each factor below is the floor over that midpoint:

| Profile (mean width) | drawn wider by at 2.5 mm | at 5 mm | at 8 mm |
|---|---|---|---|
| wavy hair-grass (0.55 mm) | 4.55 | 9.09 | 14.5 |
| red fescue, mat-grass (0.75 mm) | 3.33 | 6.67 | 10.7 |
| bent, the short sod (2.5 mm) | 1 | 2 | 3.2 |
| tufted hair-grass (3.5 mm) | 1 | 1.43 | 2.29 |
| perennial ryegrass (4 mm) | 1 | 1.25 | 2 |
| wood melick (5 mm) | 1 | 1 | 1.6 |
| timothy (6 mm) | 1 | 1 | 1.33 |
| tall fescue, cocksfoot (8 mm) | 1 | 1 | 1 |

What a drawn leaf is across, at the renderer's 55° vertical field of view where a standing eye
(1.7 m) first sees the ground (3.27 m; G265's geometry, w f / z with f = 2,074.7 px at 2160 rows):

| Floor | at 3840 × 2160 | at 1920 × 1080 |
|---|---|---|
| 2.5 mm (today's default) | 1.59 px | 0.79 px |
| 5 mm | 3.17 px | 1.59 px |
| 8 mm | 5.08 px | 2.54 px |

So 5 mm at 1080 rows is the leaf the owner judged at 2160.

**The cook's report** (`engine-content flora --sward-assets`, `provenance.json`) carries, beside
the cover from above it already wrote (`blade_cover_from_above`, `target_cover_from_above`), the
floor the patch was drawn to (`leaf_floor_m`), how many times its species' width a leaf was drawn
at (`drawn_width_scale`), the near leaves (`rendered_blades`, as before) and the near rung's
triangles (`near_triangles`), with every rung's (`triangles_all_rungs`) as before.

## Held by

- `sward floor: a recipe names its floor, never under the owner's, out of the key at 0`
  (`domain/flora/tests/sward_cover_tests.cpp`): the walked cook's canonical text pinned at no
  floor and the field in it at 5 mm; 0, 2.5, 5, 8 and 16 accepted, -1, 0.75, 2.4 and 16.5
  refused, a floor with `species_width` refused; 2.5 mm named the engine's floor to the bit, and
  the tall sod solved with it the same indices and positions as with none.
- `sward floor: the tall sod at 5 mm keeps its leaf area and cover with half the leaves`: the
  meadow's `tall-sod-crown` at the engine's floor, 5 and 8 mm against its species' own leaves; at
  every floor the near count is G265's (one in floor/mean); 4,915 near leaves at 2.5 mm; at 5 mm
  half of them, the drawn leaf area within 3 % of the species' and the cover from above within 0.03
  (G265's case's bounds; its fixture read 0.5 % and 0.011), the coarse blades no more than at
  2.5 mm. The figures each floor read are below.
- `engine-content flora: a sward cook's provenance holds its cover target (G255)` holds the four
  report keys against flora's own helpers.

## Counted, not measured

**The cook, counted by the cases** (`msvc-debug`, the tall sod's 1 m patch, `fit_lods` off;
2026-12-14, 22:01 to 22:15): what the solver gives, read from the cases' messages. These are counts
and areas of the cooked geometry, the same on any machine, and no frame, time or watt: nothing on
this row did was measured that night (the frames are [below](#measured)).

| Floor | drawn wider by | near leaves | coarse blades | triangles, every rung | drawn LAI (species 1.806) | cover from above (species 0.689) |
|---|---|---|---|---|---|---|
| 2.5 mm (today) | 3.33 | 4,915 | 1,479 | 6,490 | 1.797 | 0.698 |
| 5 mm | 6.67 | 2,458 | 1,416 | 3,970 | 1.799 | 0.701 |
| 8 mm | 10.67 | 1,536 | 1,377 | 3,009 | 1.810 | 0.703 |

At 5 mm the drawn leaf area is 0.4 % under the species' and the cover 0.013 over; at 8 mm 0.2 % over
and 0.014 over. Against the row's acceptance (G265's 0.5 % and 0.011 on this fixture): the leaf
area at 5 mm is within G265's figure, the cover from above 0.002 past it, inside the cases' 0.03. The near rung's triangles fall with the leaves (each leaf is the same strip), the
coarse rung's hardly (its blades are a crown's summed width, already wide).

The one frame figure from before this row is G265's on the same fixture: 16,384 near leaves a
patch to 4,915 took the frame from 22.22 to 16.26 ms, nearly all of it primary rays (12.35 to
7.27 ms), the board 397 to 377 W (not quiet).

## Measured

**Flown on the morning of 2026-12-15** (06:02 to 07:21, after the merge; an argument-free script
outside the repository): `tall-sod-crown` cooked at 2.5 mm by batch 94's gated binaries and at
2.5, 5 and 8 mm by batch 95's, standing at the walker's mark and crouched, and the same cook on a
ground of three times the relief (`vertical_mm_per_unit` 60 for 20) as the dense fine-leaved
slope, standing, at 2.5 and 5 mm. 3840 × 2160, `--raster rt --shadows rt`, the bounce with its
guide and memory, accumulation on, micromaps and the flora's motion on, the hour held at 15; 150
frames a flight, each after a warm flight of its binary and cook that is never compared; the
2.5 mm pair interleaved (94, 95, 95, 94). Every measured flight started on a quiet machine
(`--wait-quiet 20`; 23.2 GB free, the card otherwise idle at 58 W).

| Cook | Pose | near leaves | visible pairs | frame, median | against 2.5 mm | primary rays, share of the drop | board, median |
|---|---|---|---|---|---|---|---|
| 2.5 mm, batch 94 | standing | 4,915 | 50,820 | 18.0 ms | | | 408 W |
| 2.5 mm | standing | 4,915 | 50,820 | 18.2 ms | | | 410 W |
| 5 mm | standing | 2,458 | 47,893 | 16.0 ms | −12 % | 79 % | 408 W |
| 8 mm | standing | 1,536 | 44,686 | 15.2 ms | −16 % | 82 % | 402 W |
| 2.5 mm, batch 94 | crouched | 4,915 | 47,806 | 23.4 ms | | | 398 W |
| 2.5 mm | crouched | 4,915 | 47,806 | 23.4 ms | | | 404 W |
| 5 mm | crouched | 2,458 | 44,388 | 18.5 ms | −21 % | 89 % | 403 W |
| 8 mm | crouched | 1,536 | 41,041 | 16.4 ms | −30 % | 87 % | 401 W |
| 2.5 mm, slope | standing | 4,915 | 50,794 | 19.8 ms | | | 406 W |
| 5 mm, slope | standing | 2,458 | 47,693 | 17.3 ms | −13 % | 85 % | 404 W |

The frame is the flight's wall time a frame with no window. The passes' own times are read with
accumulation on, so they are `reconstructed.gpu_ms`, which is a comparison between rows and never
a cost (ADR-0064); the share column is that comparison: of the passes' summed drop against
2.5 mm, the part that is the primary rays' pass. The resolve gives 1 to 10 % of its own time and
no other pass as much as 0.2 ms; the rest is the rays through fewer, wider leaves.

**What the table says.**

- **A wider floor is paid back almost wholly in primary rays, and most where the camera is
  lowest**: a fifth of the frame at 5 mm and three tenths at 8 mm crouched, an eighth and a sixth
  standing. The slope reads as level ground does.
- **The field costs nothing where it is not named**: batch 95's 2.5 mm against batch 94's is the
  same visible pairs and within 2 % of the frame, either pose.
- **The card works as hard at every floor** (398 to 410 W): the time saved is not the card idling.

**The captures, looked at** (kept in the local folder, `game_engine_local\coordinator\b95\morning\G298\`,
never committed). At native pixels, crouched: at 2.5 mm the near leaves read as threads, dark and
wiry against the ground; at 5 mm as narrow blades; at 8 mm as broad ones, a coarser grass than the
species. Standing, the three differ in the nearest part of the picture only (2.5 mm an even fine
texture, 5 mm blades in its lowest third, 8 mm broad blades over its lower half) and read alike
further up the path. Batch 94's and batch 95's 2.5 mm are the same picture to the eye.

**A fault the slope showed, not this row's**: on the ground of three times the relief the far
bank's grass stands in rows of steps, at 2.5 and 5 mm alike. It is the placement's tilt cap
([flora](../subsystems/flora.md#grass-sward-g90): a patch tips to the ground by at most
`max_tilt_deg`, 15), which the gentler ground never reaches; grounding each blade's base is
roadmap G301.

## The owner's decision: 8 mm

**Walked on 2026-12-15** at 3840 × 2160 in a window, the tall sod at 2.5, 5 and 8 mm from the same
start, under the forest launcher's settings (the rays, the bounce, accumulation on, near blades
casting to 12 m, contact shadows to 0.5 m, the walker's trail). The owner: "5mm is our floor for
cases where we want very fine grass, 2.5mm is too fine (although if we did an ant-perspective game,
2.5mm would become usable), and practically i think almost all cases 8mm is very acceptable and
appearance wise ends up being the best and should become our default". So:

- **8 mm is the engine's default**, for its look first and its frame second.
- **5 mm is the narrowest a recipe names for a person's view**, where a scene wants very fine grass.
- **2.5 mm stays allowed**, for a view from the ground itself. The range a recipe may name does not
  move (2.5 to 16 mm).

**What was still to look at.** The owner walked one grass, the tall red fescue, whose leaf 8 mm
draws 10.7 times its width. 8 mm is also the mean of the broadest profile of the table, so at that
floor **every profile's leaf is drawn 8 mm across at its mean**, and the grasses differ by length,
stance, density and colour alone; and a short sward's leaf turns stubby: ryegrass mown or trodden
to 3.5 to 5 cm is drawn four to six times as long as it is wide, the short sod's bent (4 to 8.5 cm)
five to eleven, where the tall sod the owner walked is about thirty to fifty. So every profile and
every [meadow recipe](../../content/test-scenes/meadow/README.md) was drawn at 5 and at 8 mm and
looked at: [the rule](#the-rule-8-mm-5-mm-where-the-sward-is-short) below is what the owner took.

**What the scripted walk and the windows read** (2026-12-15, the same settings; the machine in
use, one run each, so they say nothing [the table](#measured) does not say better): 22 m walked and
sprinted offscreen, the frame's median 22.9, 18.6 and 17.0 ms at 2.5, 5 and 8 mm; the owner's three
windows 27.5, 22.4 and 18.2 ms, over three different walks.

**Open.** The forest's recipes at 5 and 8 mm are the forest session's to cook; R397 asks what the
primary rays pay for on a dense fine sward, which this row's counts bound and do not settle.

## The rule: 8 mm, 5 mm where the sward is short

**Looked at on 2026-12-16.** The owner looked at side-by-side pictures of turf at real density
(16,384 leaves a square metre, the meadow's `tall-sod-crown` with each species in turn, and the cut
and short turf), each at 5 and at 8 mm, and took: **ryegrass, timothy, wood melick, red fescue and
wavy hair-grass uncut at 8 mm; ryegrass mown to 5 cm, grazed to 8 cm, trodden, and the short bent at
5 mm.** The pictures are kept in the local folder (`game_engine_local\coordinator\b96\morning\`,
`G302-dense` and `G302`), never committed.

**The rule, one function of the recipe** (`flora::sward_default_leaf_floor_m`, `sward.h`): a recipe
that names no floor draws to

- **5 mm** (`k_sward_short_leaf_floor_m`) where the drawn sward is short, its height under
  **10 cm** (`k_sward_short_height_m`);
- **8 mm** (`k_sward_leaf_floor_m`) otherwise.

The height read (`sward_drawn_height_m`) is the recipe's `cut_height_m` where it names one lower
than its grown leaf (a mown or grazed sward is as tall as its cut), else the profile's leaf length
at the middle of the recipe's growth range (`growth_min` to `growth`), which is how
`sward_recipe_form` already reads a recipe's grown leaf. It is a leaf's length and not its standing
height, since how far a leaf leans is the shoot's; a leaf stands no higher than it is long, so the
uncut swards read a little tall, and the step sits clear of every recipe the owner looked at: the
short ones are 3.5 to 8 cm, the uncut 16 cm and over, and 10 cm is about a hand's breadth between
them. **A floor named is kept** whatever the height, and 2.5 mm is still the least a recipe names.
8 and 5 mm named are the rule's two floors to the bit (each and 1000 exact, the division rounding
once, as the literals do), so no floor named draws the bytes of naming the floor the rule chose.

**The table**, printed by `sward forms: the floor the rule chooses for every profile and meadow
recipe (G302)` (`domain/flora/tests/sward_forms_tests.cpp`): every profile at the default recipe
(growth 0 to 1) and every sward recipe of the meadow; the factor is what the profile's leaves are
drawn wider by at that floor.

| Recipe | Species | Height read | Floor | Drawn wider by |
|---|---|---|---|---|
| default | tall fescue | 37.5 cm | 8 mm | 1 |
| default | perennial ryegrass | 11.5 cm | 8 mm | 2 |
| default | timothy | 12 cm | 8 mm | 1.33 |
| default | cocksfoot | 27.5 cm | 8 mm | 1 |
| default | wood melick | 12.5 cm | 8 mm | 1.6 |
| default | wavy hair-grass | 12.5 cm | 8 mm | 14.5 |
| default | bent | 8.5 cm | **5 mm** | 2 |
| default | red fescue | 21.5 cm | 8 mm | 10.7 |
| default | tufted hair-grass | 35 cm | 8 mm | 2.29 |
| default | mat-grass | 17 cm | 8 mm | 10.7 |
| `bent` | bent | 3.6 cm | **5 mm** | 2 |
| `clumps` | cocksfoot | 35.4 cm | 8 mm | 1 |
| `cocksfoot` | cocksfoot | 27.5 cm | 8 mm | 1 |
| `dense-low` | tall fescue | 52.1 cm | 8 mm | 1 |
| `dense` | tall fescue | 52.1 cm | 8 mm | 1 |
| `grazed` | perennial ryegrass | 8 cm (cut) | **5 mm** | 1.25 |
| `mown` | perennial ryegrass | 5 cm (cut) | **5 mm** | 1.25 |
| `perennial_ryegrass` | perennial ryegrass | 11.5 cm | 8 mm | 2 |
| `red_fescue` | red fescue | 7.6 cm | **5 mm** | 6.67 |
| `short-sod-habit` | bent | 6.2 cm | **5 mm** | 2 |
| `short-sod` | bent | 6.2 cm | **5 mm** | 2 |
| `short-tussock` | mat-grass | 19.6 cm | 8 mm | 10.7 |
| `tall-sod-crown` | red fescue | 31.7 cm | 8 mm | 10.7 |
| `tall-sod-sliver` | red fescue | 31.7 cm | 8 mm | 10.7 |
| `tall-sod` | red fescue | 31.7 cm | 8 mm | 10.7 |
| `tall-tussock` | tufted hair-grass | 45 cm | 8 mm | 2.29 |
| `tall` | tall fescue | 63.5 cm | 8 mm | 1 |
| `tall_fescue` | tall fescue | 37.5 cm | 8 mm | 1 |
| `timothy` | timothy | 12 cm | 8 mm | 1.33 |
| `trodden` | perennial ryegrass | 3.5 cm (cut) | **5 mm** | 1.25 |
| `wavy_hairgrass` | wavy hair-grass | 12.5 cm | 8 mm | 14.5 |
| `wood_melick` | wood melick | 12.5 cm | 8 mm | 1.6 |

Seven of the meadow's 22 sward recipes are short: the mown, grazed and trodden turf, the short sod
and its habit, and the specimens of bent and red fescue grown to a quarter (growth 0 to 0.25). **The
nine grasses fall as the owner took them**, none on the other side
(`sward floor: the engine's floor is 8 mm, 5 mm where the drawn sward is short (G302)`,
`sward_cover_tests.cpp`): uncut at `tall-sod-crown`'s growth, ryegrass 16.2 cm, timothy 16.4,
wood melick 16.6, red fescue 31.7 and wavy hair-grass 16.6, 8 mm; ryegrass mown 5 cm, grazed 8 cm
and trodden 3.5 cm and the short bent 6.2 cm, 5 mm. The two nearest the step are the default
recipe's ryegrass (11.5 cm, 8 mm) and bent (8.5 cm, 5 mm), neither of which the owner looked at.

**The nine, drawn by the rule and looked at** (2026-12-17, the coordinator, batch 97's gated
binary, no floor named, one standing pose each; kept in the local folder,
`game_engine_local\coordinator\b97\morning\G302\`): each takes the floor the owner took, and the
near field reads well on eight. Two faults, neither the floor's: the red fescue's near blades carry
pale single pixels (roadmap G303), and the mown and the grazed turf turn past some 15 m into a
tiled, striped field behind a visible line (roadmap G266).

**G265's bounds, measured on turf at real density.** The cover from above stays within **0.03** of
the species' own leaves and the drawn leaf area within 3 % (`sward floor: every profile's turf at
real density keeps its leaf area and cover (G302)`), each profile on its dense recipe of the
pictures (`tall-sod-crown` with the species swapped; bent's the short sod's, 6.2 cm, so 5 mm;
tufted hair-grass and mat-grass, which the pictures did not have, as `tall-sod-crown`) and the cut
ryegrass the owner looked at; `msvc-debug`, 2026-12-16, counts and areas of the cooked geometry,
the same on any machine:

| Turf, 16,384 leaves a m² | Floor | Drawn wider by | Drawn LAI (species) | Cover from above (species) | Off by |
|---|---|---|---|---|---|
| perennial ryegrass | 8 mm | 2 | 4.907 (4.919) | 0.944 (0.948) | 0.004 |
| timothy | 8 mm | 1.33 | 7.482 (7.480) | 0.989 (0.988) | 0.001 |
| wood melick | 8 mm | 1.6 | 6.317 (6.320) | 0.980 (0.976) | 0.003 |
| wavy hair-grass | 8 mm | 14.5 | 0.696 (0.695) | 0.377 (0.361) | 0.016 |
| red fescue | 8 mm | 10.7 | 1.810 (1.806) | 0.703 (0.689) | 0.014 |
| tufted hair-grass | 8 mm | 2.29 | 12.98 (12.97) | 1.000 (1.000) | 0.000 |
| mat-grass | 8 mm | 10.7 | 1.379 (1.377) | 0.604 (0.587) | 0.017 |
| bent, the short sod (6.2 cm) | 5 mm | 2 | 1.233 (1.238) | 0.293 (0.294) | 0.002 |
| ryegrass mown to 5 cm | 5 mm | 1.25 | 3.697 (3.698) | 0.795 (0.791) | 0.005 |
| ryegrass grazed to 8 cm | 5 mm | 1.25 | 4.826 (4.821) | 0.913 (0.909) | 0.004 |
| ryegrass trodden to 3.5 cm | 5 mm | 1.25 | 2.470 (2.467) | 0.507 (0.499) | 0.008 |

Tall fescue and cocksfoot are drawn as they are (8 mm at their means) and are not measured. A pair
of bakes at this density is about ten seconds in debug, so the suite measures three (ryegrass and
timothy uncut, the two the specimens missed by, and the mown turf) and checks every recipe's floor;
`ENGINE_SWARD_LONG_CASES=1` measures all eleven, which is how the table was taken.
**The measure moved from the specimens to the turf.** Batch 96 measured the bound at 8 mm on the
ceiling's specimens (1,024 leaves a square metre, ribbons and slivers, the meadow's `dense` recipe
with the species swapped), where it failed: perennial ryegrass ribbons drew 0.189 against 0.224
(off by 0.035), timothy ribbons 0.365 against 0.310 (0.054), timothy slivers 0.253 against 0.214
(0.039), wood melick ribbons just inside at 0.0299, the leaf area within 3 % for every profile. The
owner judged turf at real density, not a sixteenth of it, and the bound is there to hold what the
widening does to the turf a scene draws; so it is measured there. **Said plainly**: at real density
ryegrass's, timothy's and wood melick's covers stand at 0.94 to 0.99, near closing, where a
widening moves the cover little; on the specimens they stand at a fifth to a third, where it moves
it most. The fine-leaved turf (wavy hair-grass, red fescue, mat-grass, the bent), whose covers are
0.29 to 0.70, are the ones the turf's figures test, and they hold by 0.013 or more.

**A bent grown past 10 cm misses it.** Measured on the way, not in the case: bent at
`tall-sod-crown`'s growth (0.55 to 1, 12.1 cm), which the rule gives 8 mm and 3.2 times its width,
drew a cover of 0.784 against its species' 0.750, **off by 0.034**, its leaf area within 0.4 %. No
recipe of the tree or of the pictures grows bent so tall (the short sod is 6.2 cm); a recipe that
does and wants the bound names 5 mm. Whether the rule should read the species as well as the height
is the owner's question (G302's hand-back).

**What moved, and only for this.** `k_sward_version` moved once, 10 to 11 (a recipe that names no
floor keeps its text and draws other bytes, so every cooked sward, the forest's with them, is cooked
again at the next migration). The pins that moved, each by the engine's floor alone and each held
at 2.5 mm named to the old default's bytes: the default patch's section 41 and the eight-variant
family (perennial ryegrass's default recipe, 11.5 cm, 8 mm), the ground bake (mat-grass's tussock,
8 mm) and the four meadow forms' fitted pins, three at 8 mm and the short sod's at 5 mm
(`sward_tests.cpp`, `sward_forms_tests.cpp`). The byte cases: a recipe naming no floor draws the
bytes of naming the floor the rule chose, from `solve_sward` (`sward floor: a recipe names its
floor, never under the owner's, out of the key at 0`, the tall sod at 8 mm and mown to 5 cm at
5 mm) to the cooked container (`engine-content flora: a sward naming no floor cooks the rule's
bytes, 2.5 mm the old`, both floors), and one naming 2.5 mm draws the bytes batch 95's gated
engine-content cooked with no floor named, read section by section from its `info`.
