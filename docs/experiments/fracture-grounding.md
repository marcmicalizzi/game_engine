# What solids break into, before the blow is known (S47, 2026-12-23)

**Status:** read for the kernel of [fracture](../subsystems/fracture.md); nothing measured here, and the kernel is written as text and not built. Every figure below is a source's, with how far the source was read; a field with no source is said to have none, and the kernel refuses a build that needs it until its caller gives it.

**The question.** A thing that breaks at run time needs its pieces ready ([05 §5.8](../plan/05-simulation.md#58-destruction)). Which shapes and sizes of piece does each material call for, and how much of that can be known when the asset is built?

**The short answer.**

- **Size depends on the blow.** Every source that measured it found the pieces changing with the energy or the speed of the impact. A build does not know either, so it can fix how sizes are *spread* and not how large the largest is. The largest size is the caller's.
- **Stone and concrete** have a published spread: a power law with an exponent near 2.5. It is contested, and the page says by what.
- **Brickwork** breaks along its units, and a unit has standard dimensions.
- **Glass** has a published topology, spokes and rings, whose counts follow the impact speed.
- **Timber** parts along its grain. How long a splinter is for its width has no source here.
- **Metals** are not covered: no source was opened, and the kernel refuses them.
- **The kernel's shapes are not a rock's shapes.** Cells about random points have about 15.5 faces; measured rock fragments have about 6.6. This is the largest known untruth in the result.

## What was read, and how

| Source | How far it was read | Terms |
|---|---|---|
| Domokos, Jerolmack, Kun and Török, "Plato's cube and the natural geometry of fragmentation", PNAS 2020, [10.1073/pnas.2001037117](https://doi.org/10.1073/pnas.2001037117), arXiv:1912.04628v2 | the text, its first four fifths, in an HTML rendering of the preprint | arXiv's non-exclusive licence |
| Turcotte, "Fractals and fragmentation", J. Geophys. Res. 91, 1986 | the abstract only | not seen |
| Carpinteri and Pugno, "Scaling laws for fragmentation energy dissipation in impacts and explosions" | parts of the text of the authors' own copy | none stated |
| Impact on steel-fibre recycled concrete, Fractal Fract. 2024, 8(9), 505 | the text | CC BY 4.0 |
| Drop tests of mortar spheres, Rock Mech. Rock Eng. 2022, [10.1007/s00603-022-03114-0](https://doi.org/10.1007/s00603-022-03114-0) | most of the text | open access; the exact licence was not seen |
| Vandenberghe, Vermorel and Villermaux, on the star-shaped cracks of impacted plates, Phys. Rev. Lett. 110, 174302, 2013 | **not read**: its host refused. A science magazine's account of it was | not seen |
| Cracks in laminated glass under a drop weight, PLoS ONE, [10.1371/journal.pone.0098196](https://doi.org/10.1371/journal.pone.0098196) | the page | CC BY |
| Falcão and Parisio, "Fragmentation of brittle plates by localized impact", arXiv:1409.0020 | the text, in an HTML rendering of the preprint | arXiv's non-exclusive licence |
| Senalik and Farber, *Wood Handbook* chapter 5, FPL-GTR-282, USDA Forest Products Laboratory, 2021 | parts of the text | a United States government publication; no statement of terms seen on it |
| Brick Industry Association, Technical Note 10, February 2009 | the text of the tables used | no statement of terms found in the text searched |
| Brick-to-mortar bond, Materials and Structures 2023, s11527-023-02144-6 | **a search result's summary only** | not seen |

Figures and facts are taken from them, and no text, table or picture is copied. No program's source was opened.

## Stone and concrete

**Sizes.** If the number of pieces larger than a size *r* goes as *r* to the power −*D*, a small *D* means few fines and a large one means many. Carpinteri and Pugno tabulate, from Turcotte's book of 1992: granite 2.22, gneiss 2.13, quartzite struck by a projectile 2.55, basalt struck by a projectile 2.56, broken coal 2.50; from the same table, outside the 2 to 3 most crushing gives, crushed quartz 1.89 and volcanic ash 3.54. Their own test of crushed concrete gave 2.48.

The kernel takes **2.56 for stone**, the struck rock among the natural ones, and **2.48 for concrete**. Both are fields.

**From D to a rule.** Turcotte's model halves a cube along each axis into eight, and lets each of the eight break again with one probability *p*, the same at every size. A generation then holds 8*p* times as many cubes as the last at half the side, so 2^*D* = 8*p* and ***p* = 2^(*D* − 3)**: 0.737 for 2.56 and 0.697 for 2.48. This is derived here from the definition; the paper's own text was not read. The kernel's blocks are that model with a depth: `levels` halvings and no more, because a break to dust has no use for a chunk.

**What speaks against it.**

- The mortar spheres (114 drops, 50 to 200 mm across) gave spreads that are **not** a straight line on a logarithmic scale, which their authors read as contradicting a scale-invariant law. Their largest pieces shrank as the speed rose.
- The fibre concrete's exponent rose with the pressure of the test, from 1.36 to 1.85 at 0.4 MPa to 1.78 to 2.28 at 0.6 MPa. *D* is not a constant of a material.
- Domokos and others report the two-dimensional pieces of a shattered dolomite as not following a power law of mass.

So the exponent says "more small pieces than large, in about this proportion" and no more.

**Shapes.** The same paper gives, as averages:

| What | Faces | Corners |
|---|---|---|
| cells about random points (Poisson-Voronoi) | 15.5 | 27.1 |
| a solid cut by random planes | 6 | 8 |
| their model of one piece broken in two, again and again | 6.58 | 8.74 |
| 556 fragments of dolomite, measured | 6.63 | 8.93 |

**Rock breaks into cuboids on average, and this kernel's cells are rounder than that.** The paper names only a rare case, septarian nodules, as a natural match for the three-dimensional Voronoi pattern. The plan chose Voronoi for its first version, and the reason to keep it is mechanical: its cells are convex, meet face to face and are decided one at a time. A law that halves by planes would give six-faced pieces, at the price of pieces that meet part of a face, and it is proposed as a row of its own.

## Brick masonry

- **The unit.** The modular brick is nominally 8 in. long, 2 2/3 in. high and 4 in. wide with its 3/8 in. joint; its specified size is 7 5/8 by 2 1/4 by 3 5/8 in., and three courses rise 8 in. (Technical Note 10). In metres, 0.2032 by 0.0677 by 0.1016. **Half running bond**, each course moved by half a brick, is the note's basic pattern, and the kernel's default.
- **Where it parts.** That the joint between brick and mortar is the weakest place in a wall is known here only from a search result's summary. The kernel therefore marks each face between two bricks (`k_face_between_units`) and gives it no strength.
- **Half bricks.** Two chunks a brick is a choice and not a figure: it is the least that lets a brick break, and the only one that keeps the lattice a product of three rows when the bond is a half.

## Glass

- **Topology.** Falcão and Parisio count the pieces of a plate struck in front as *N* = *N_r* (*N_c* + 1), for *N_r* radial and *N_c* circular cracks. Their examples have 29 radial and 7 circular, and 19 and 9. The circular ones stand closer together near the point struck. The kernel's count is the same product, with one more piece at the centre: `sectors` × rings + 1.
- **How many spokes.** The account read of Vandenberghe and others says the number of radial cracks grows as the square root of the impact speed, over 5 to 100 m/s and plates of 0.15 to 3 mm, and that circular cracks come in at higher speed. In laminated glass under a 2 kg weight the page read counts 15 to 65 radial cracks at 2.42 m/s and 18 to 112 at 3.7 m/s, over 100 tests: **one speed gives a factor of four**.
- **So** `sectors`, `first_ring_m` and `ring_growth` have no single value and `law_of` leaves them zero. No source read gives a ring's spacing in metres.
- **Toughened glass** breaks into small dice throughout, not in a star. No source was opened for it, and the kernel names only annealed glass.

## Timber

- **Direction.** The *Wood Handbook* gives a tensile strength along the grain of 107,600 kPa for interior north Douglas-fir against 2,700 kPa across it, at 12 % moisture: a ratio of 40. It says cracks run along the grain, whichever way they start, because the wood is weak across it. Its mode I fracture toughness for cracks along the grain is 220 to 550 kPa·√m.
- **Length for width.** A ratio of strengths is not a ratio of lengths. No source read gives a splinter's proportions, so `grain_stretch` is zero in timber's law and the caller's to set.

## Metals

Metals bend and tear before they part, and a pattern of convex blocks says nothing true about that. No source was opened. `law_of(metal)` returns `SiteLaw::none` and the kernel refuses it as `not_brittle`.

## What each field rests on

| Field | Rests on | In `law_of` |
|---|---|---|
| `dimension` | the table above | stone 2.56, concrete 2.48; timber and ungrounded **no source**, 0 |
| `top_size_m` | nothing: it depends on the blow | 0, refused |
| `levels` | nothing: how fine a piece is worth a body is a budget | 0, which is a law too: no block halves |
| `grain_stretch` | direction sourced, amount **no source** | 1; timber 0, refused |
| `unit_m`, `course_shift` | Technical Note 10 | the modular brick, half running bond |
| `cells_per_unit` | a choice | 2 |
| `sectors`, `first_ring_m`, `ring_growth` | topology sourced, amounts depend on the blow | 0, refused |
| `radial_jitter` | nothing | 0: a regular star |

An asset whose material is none of these takes `ungrounded`: the isotropic law, with every number its caller's.

## What a build cannot know

**Where the blow lands.** Pieces are finer near it. The graded law spreads its fine pieces evenly through the solid, and the radial law's centre is a guess until something strikes.

**How hard.** The sources disagree on the law and agree on this: more energy, smaller pieces and more of them.

So the kernel's output is a pattern for a material at a size, never a claim about one impact. What a run-time row can do with it: keep pieces far from the blow joined, by `unit` or by whatever holds them; choose between two or three patterns built at different `top_size_m`; or build a pane's pattern about the true point, which is small enough to think of doing late. None of that is here.

## What would settle more

- A source for the sizes of masonry debris by impact, and for the mortar bond, read in full.
- The glass paper itself, for the constant in front of its square root.
- Splinter proportions of broken timber, measured.
