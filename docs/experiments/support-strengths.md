# S46: the strengths behind the support graph's defaults

Grounding for [support](../subsystems/support.md) (roadmap S46, first stage): which figures
the default strength of a material category comes from, which were read and which were not, and
what was chosen inside them. The rule the figures feed is on the subsystem page; it is
not a structural analysis, and nothing here makes it one.

**Read this first.** This stage was written where a package registry and one code host could be
reached and nothing else. One source behind the figures here could be read whole, a transcription
of EN 338's tables. A dataset of deck joist spans was opened too: no licence was found for it, and
nothing of it is used (source 3). Everything else this stage set out to read (brick, rubble stone,
thatch and tile, and a floor joist span table) **was not read**, so no number for it is in the
code: those four
categories record no strength and are off by default, as
[ADR-0020](../adr/0020-physically-reactive-world-by-default.md) has it for a category that
defines none. The rows below say so one by one, with what to read to close each.

## Sources

| # | Source | What was read |
|---|---|---|
| 1 | EN 338:2016, *Structural timber. Strength classes*, Table 1 (softwood, classes from edgewise bending tests) and Table 3 (hardwood) | **Not the standard itself**, which is sold and whose publishers' hosts were not reachable. Read: the tables as transcribed, value by value, in the open-source Blueprints library (the `Blueprints-org/blueprints` repository on GitHub, `blueprints/codes/eurocode/en_338_2016/chapter_5_classification_of_structural_timber/table_1.py` and `table_3.py`, commit `ee03e45e`, 2026-12-14), which names EN 338:2016 as its source document for each table (and for each column, by this row's writer's reading, not seen again on 2026-12-26). Rows read: C14 to C40 of Table 1, D30 to D45 of Table 3. **The reading is of that commit only.** **The order things were read in**: the two table files first, by this row's writer, whose figures were on this page by 2026-12-21; the licence afterwards, noted here on 2026-12-22 as the MIT License by its `LICENSE` file, then read on the host on 2026-12-26, first the README's statement on the repository's page and then the `LICENSE` file; and last, on 2026-12-26, the two table files again, when every figure carried here and in the module was checked against them, 30 of 30 matching, as the fetch tool reported the numbers. **The library's licence is the MIT licence**, by that `LICENSE` file at that commit and by name in its README there; the host's own licence field names none. The file's copyright line is `Copyright © 2025 Blueprints`. **What was taken is the figures of the two tables, value by value, and no code**: they stand here and in the module as numbers in the engine's own tables and types, and the library's name and file paths stand in this row alone, as the citation. An older release or commit of it may have carried another licence, and nothing was or is to be taken from one. **What that licence covers**: it is the library's licence for the library's own files, the transcription included as that library's work; it says nothing for the standard's publisher or for the standard's text, which was not opened. By this row's writer's reading, a disclaimer of the library says its values are to be checked by the user; it was not seen again on 2026-12-26, and neither table file was reported to carry one. The figures agree with the transcription, and **they have not been checked against the standard here** |
| 2 | A search engine's summary of two pages on the weight of roofing (a roofing reference chart and an engineering reference table) and of an FAO farm-structures chapter | The summary only; none of the three pages could be opened. A search summary pins nothing, so none of its figures is on this page, and nothing from it is used |
| 3 | A dataset of deck joist spans (`cleartoolhub/woodworking-code-and-material-data` on GitHub, `data/deck-joist-spans.csv`, commit `0ccb17b6`) | The file was opened and rows of it were read. **No licence was found for it, so nothing of it is used**: no figure from it is on this page, in the code or in a test |

Not found and not read: any table of masonry strength (brick in lime mortar, rubble stone), any
thatching reference for the weight of a coat, any floor joist span table, and EN 1995-1-1's
modification and partial factors.

## Timber

EN 338 gives, for each strength class, characteristic values. **Characteristic means the 5th
percentile, not an average**: 95 of 100 pieces of the class are stronger. Every strength below
is one; density is given both ways, and the two rows say which.

**Every timber value on this page and in the code's defaults is taken from a transcription, to
be checked against the standard**: EN 338:2016 itself was not read (source 1), and the values
stand so marked until someone reads it.

The pinned hash of a seeded frame is worked out from the softwood bearing value through the
frame's capacities: it holds the module's arithmetic and not the figure, and is taken again if the
figure changes.

An earlier writer of this page consulted two publications for the C16 row and noted that they
agree with it. **The two are not named in any record**, so the comparison cannot be repeated and
**pins nothing**: it is `SOURCE-OWED` until the two are named and read, and the C16 figures rest on
the library's transcription without it. The same note says that D30's
compression figures, 24 along and 5.3 across the grain, were seen in the library's transcription
only. That cannot be repeated either; it is kept as a caution, and the two are marked † below and
where the code takes one.

| Quantity | Symbol | C16 | C24 | D30 | D40 | Source |
|---|---|---|---|---|---|---|
| Bending strength, N/mm^2 | f_m,k | 16 | 24 | 30 | 40 | 1 |
| Compression **parallel** to the grain (a post along its length), N/mm^2 | f_c,0,k | 17 | 21 | 24 † | 27 | 1 |
| Compression **perpendicular** to the grain (a bearing), N/mm^2 | f_c,90,k | 2.2 | 2.5 | 5.3 † | 5.5 | 1 |
| Shear, N/mm^2 | f_v,k | 3.2 | 4.0 | 3.9 | 4.2 | 1 |
| Density, characteristic (5th percentile), kg/m^3 | rho_k | 310 | 350 | 530 | 550 | 1 |
| Density, **mean**, kg/m^3 | rho_mean | 370 | 420 | 640 | 660 | 1 |

What the code takes (`k_strengths` in `domain/support/src/graph.cpp`, held by the test "the
defaults are the cited figures"), each figure taken from a transcription, to be checked against
the standard:

| Category | `bearing_kpa`: compression perpendicular to the grain, characteristic | `bending_kpa`: bending strength, characteristic | `density_kg_m3`: mean density | From |
|---|---|---|---|---|
| `timber_softwood` | 2,200 kPa | 16,000 kPa | 370 kg/m^3 | C16: f_c,90,k, f_m,k, rho_mean |
| `timber_hardwood` | 5,300 kPa † | 30,000 kPa | 640 kg/m^3 | D30: f_c,90,k, f_m,k, rho_mean |

† By the note above, hardwood's bearing value, 5,300 kPa, was seen in that transcription alone.

**The two timber categories are destructible (on) by default only because these figures exist.**
`category_on` asks one thing of a category that no setting forces either way: whether its
recorded `bearing_kpa` is not zero. The two timber rows record one and so are on; brick, rubble
stone, thatch and tile record none, for want of any figure, and so are off. Nothing else about
timber earns it the default: were the transcription's values withdrawn, timber would be off with
the rest.

**No figure here is a post's strength.** A post loaded along its grain is in compression
parallel to the grain, 17 N/mm^2 for C16 and 24 † for D30, about eight and about five times the
perpendicular figure. The code records the perpendicular one alone, under the name of a bearing,
and uses it for nothing else; a capacity worked out for a post's own length from `bearing_kpa`
would be wrong by that factor. Stage 1 computes no member's capacity: every path's is its
caller's number, and `bearing_capacity_n` is offered for the contact between two members.

The choices, and why:

- **Characteristic values, not design values.** A design value is the characteristic one
  multiplied by a modification factor and divided by a partial factor, so that a building stays
  well short of breaking. The graph wants the other thing, the load at which a member does
  break, and the characteristic strength is the nearest the table has to it: it is still on the
  weak side of the truth, since most pieces are stronger than the 5-percentile, so a default
  frame gives way somewhat sooner than its real one would. The mean strength is not in the table
  and the factors were not read, so nothing is scaled.
- **Perpendicular to the grain for a bearing.** Where a beam sits on a post or a rafter on a
  plate, the member on top is pressed across its grain, and that is the weak direction by a
  factor of about eight in softwood (17 parallel against 2.2 perpendicular, N/mm^2, for C16). A
  bearing's default capacity is therefore f_c,90,k times the bearing area: `bearing_capacity_n`,
  22 kN for 100 cm^2 of softwood. The tests' and the bench's timber frame gives every path that
  capacity, the plate-on-post paths included: there it stands for the plate crushing where it
  sits, which is the weaker of the two at that contact, and not for the post.
- **C16 and D30** are choices inside the tables: a low softwood class, so that a default errs
  toward giving way, and the lowest hardwood class whose row was read. Which class a given
  species and grade falls in was not read; a game that knows its timber overrides the capacity,
  which is the caller's number on every path.
- **Mean density for mass** (370 and 640 kg/m^3, not the characteristic 310 and 530), since an
  element's weight is what it is, not a lower bound on it.
  Nothing uses it yet: this stage's elements state their mass.
- **The bending figures are recorded and unused.** A member's capacity in bending depends on
  its section and its span, and the building description has neither posts nor beams yet
  ([structures](../subsystems/structures.md)); the next stage of S46 turns the figure into a
  capacity, and should check the result against a span table read for the purpose.

**Gravity.** An element's weight is its mass times 9.80665 N/kg, the standard acceleration of
gravity, as an integer ratio (`weight_n`). The value is a defined constant and the one the tree
already uses (`k_flora_gravity_m_s2`); no source for it was opened here.

## Not read: masonry, roof coverings, joist spans

| Category or figure | In the code | State | What to read |
|---|---|---|---|
| `brick` | no strength: off by default | **unread** | A masonry design code's table of characteristic compressive strength for clay brick in lime mortar (EN 1996-1-1 with its annex, or a national assessment table for existing masonry), and a density |
| `rubble_stone` | no strength: off by default | **unread** | The same code's row for irregular or rubble stone masonry, which is several times weaker than its stone |
| `thatch` | no strength: off by default | **unread** | A covering bears nothing; what it needs is a weight per square metre of roof at a stated coat depth ([the shell's grounding](vernacular-shell.md) has the depth, 225 to 375 mm, and no weight). No weight has been read |
| `tile` | no strength: off by default | **unread** | A dead-load table (EN 1991-1-1's annex, or a national loading code). No weight has been read |
| Joist spans | none | **unread** for floors; the deck dataset that was opened (source 3) has no licence that was found, and is not used | A floor joist span table, read for the purpose |
| The timber values (`timber_softwood`, `timber_hardwood`, and every figure of the Timber section) | the two categories' defaults | **taken from a transcription, to be checked against the standard** | EN 338:2016 itself, Tables 1 and 3: the timber values checked against the standard itself |

A category switched on with `Settings::force_on` while its row is unread takes every capacity
from its caller. That is the override ADR-0020 asks for, and it is how a game with its own
numbers has stone that falls today.

## What a reader should not take from this page

That the timber figures were verified against EN 338: they were taken from a transcription, to
be checked against the standard, which was not read.
That any masonry or roofing number exists in the engine: none does. That a frame whose paths
carry these capacities would stand or fall as its real one would: the rule divides load evenly
and knows no moment ([support](../subsystems/support.md), "It is not a structural analysis").
