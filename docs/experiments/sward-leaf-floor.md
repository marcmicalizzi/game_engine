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

- **0, the default: the engine's floor**, 2.5 mm, as G265 built it. `canonical_flora_json` leaves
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
this row did is measured yet (the frame figures below are G265's and the forest's).

| Floor | drawn wider by | near leaves | coarse blades | triangles, every rung | drawn LAI (species 1.806) | cover from above (species 0.689) |
|---|---|---|---|---|---|---|
| 2.5 mm (today) | 3.33 | 4,915 | 1,479 | 6,490 | 1.797 | 0.698 |
| 5 mm | 6.67 | 2,458 | 1,416 | 3,970 | 1.799 | 0.701 |
| 8 mm | 10.67 | 1,536 | 1,377 | 3,009 | 1.810 | 0.703 |

At 5 mm the drawn leaf area is 0.4 % under the species' and the cover 0.013 over; at 8 mm 0.2 % over
and 0.014 over. Against the row's acceptance (G265's 0.5 % and 0.011 on this fixture): the leaf
area at 5 mm is within G265's figure, the cover from above 0.002 past it, inside the cases' 0.03. The near rung's triangles fall with the leaves (each leaf is the same strip), the
coarse rung's hardly (its blades are a crown's summed width, already wide).

**The frames are owed to the morning** (the brief of 2026-12-14: no flight at night). An
argument-free script outside the repository flies, after the merge, `tall-sod-crown` cooked at
2.5 mm by batch 94's binaries and at 2.5, 5 and 8 mm by batch 95's, standing at the walker's
mark and crouched, at 3840 × 2160 under the owner's settings, interleaved, with the board's watts
and the machine's state; and the meadow's cook on a ground of three times the relief (`vertical_mm_per_unit` 60 for
20) as the dense fine-leaved slope, standing, at 2.5 and 5 mm. Until it has flown, the one measured figure is G265's on
the same fixture: 16,384 near leaves a patch to 4,915 took the frame from 22.22 to 16.26 ms,
nearly all of it primary rays (12.35 to 7.27 ms), the board 397 to 377 W (not quiet).

## For the owner

**The default is not raised.** Whether the engine's floor itself rises from 2.5 mm is the
owner's choice (the brief's rule: the default draws what it drew), put to them with the morning's
figures and a standing and a crouched capture at each floor. Until then a recipe that wants wider
grass names its floor: `"leaf_floor_mm": 5` in its `sward` block.

**Open.** The forest's two trials (its hillside's recipes at 5 and 8 mm) are the forest session's
to cook; R397 asks what the primary rays pay for on a dense fine sward, which this row's counts
bound and do not settle.
