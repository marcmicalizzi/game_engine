# Cave networks: the grounding (G146)

What the cave network solver ([caves](../subsystems/caves.md#the-network)) takes from the
literature, the number chosen for each rule and where it came from, and, for each source, whether
it was read again on the night the solver was written (2026-11-10) or is carried from memory of the
published work and still owes a reading. The single passage's grounding (profiles, the stalactite's
shape) is [caves.md](caves.md) and is not repeated.

**How to read the "checked" column.** *Read*: the statement was found in the source, or in a
paper quoting it, that night. *Derived*: it follows from first principles written out below.
*Owed*: the publisher's page refused an automated reader, so the number is the literature's as
remembered; it is flagged here so the next reader checks it before leaning on it. *Not opened,
2026-12-24*: the source was asked for again that day and would not open; what a later paper that was
read says of it, or of the same thing, stands beside it. Nothing below is tuned by eye and presented
as a source's; a number that no source read gives is said to be chosen.

## What decides a cave's pattern

| Rule the solver follows | Source | Checked |
|---|---|---|
| The pattern is decided by how the water gets in. Sinkhole recharge makes a **branchwork**: tributaries that join downstream into passages of higher order. Mazes need many routes enlarging at once (steep gradients with strong undersaturation, or recharge spread evenly along many routes); ramiform caves rising thermal or sulphidic water. Structure decides where passages run, not which pattern forms. | Palmer 1991, abstract | Read |
| Branchworks are the common case: of Palmer's sample of about 500 caves, 17 % are network mazes, 14 % rudimentary single passages, 5 % ramiform or spongework, 3 % anastomotic, and the rest (about three fifths) branchwork. | Palmer 1991, as quoted by Dom and Wicks 2003 | Read (the four figures; the remainder is arithmetic) |
| Wall retreat approaches 0.01 to 0.1 cm a year, and a cave takes 10,000 to 100,000 years to reach a size a person passes. | Palmer 1991, abstract | Read |
| **Vadose passages follow the dip; shallow phreatic tubes follow the strike.** Water above the water table runs down the steepest opening it has, the dip of the bedding; at the water table it runs along the bed where the bed meets that level, which is the strike. | Palmer 1991 and Palmer 2007 (*Cave Geology*); Ford and Williams 2007, ch. 7 | Owed |
| **Levels are former base levels.** A trunk forms at the water table while the valley floor stands still; when the valley cuts down, the water finds a lower route and the old trunk is left dry above. | Palmer 1987 (*Cave levels and their interpretation*); Ford and Williams 2007 | Owed |
| A tube's long axis lies in the guiding bedding plane; a canyon is cut plumb, down from the tube it entrenches; a keyhole is the two together. | Lauritzen and Lundberg 2000; Ford and Williams 2007 | Owed (the proportions are [caves.md](caves.md)'s) |
| Phreatic tubes loop up and down across the beds, the more the fewer fissures the rock has (the four-state model). | Ford and Ewers 1978, in Ford and Williams 2007 | Owed |

**What the solver does with it.** One pattern, the common one: a branchwork. Per level a trunk is
laid along strike where the member's middle is at that level's height (so in dipping beds the
levels are offset down dip by `level_spacing_m / sin(dip)`, and in level beds they are stacked in
the member); feeders come down dip into each trunk as canyons, keyholes near the junction;
connectors run from each level down dip to the next, which is what makes the loops; the lowest
level is at the valley floor the solver finds from the ground. Mazes, spongework and hypogene
forms are not built.

## The numbers

| Number | Value | Where it is from | Checked |
|---|---|---|---|
| Base level | the lowest ground within the network's reach | the definition of a base level; found from the ground | Derived |
| Level spacing | `level_spacing_m`, 9 m by default, 4 to 40 | the content's: a valley's history is not derivable from its present ground | not a constant |
| Trunk width downstream | area proportional to distance downstream, so width as its root, from 0.71 of the full width at the head (half the area) | discharge adds at junctions and width goes as the root of discharge: downstream, at the mean annual discharge, width goes with the power 0.5, depth 0.4 and velocity 0.1 (Leopold and Maddock 1953, pp. 16 and 26: rivers, no cave). That half the discharge enters above the head is chosen | Read 2026-12-24 (the scan of a public agency's library, a US government report) |
| Meander wavelength | 11 widths, hashed within 15 % | for rivers, 10.95 times the width to a power near one, in metres: Rinaldi and Johnson 1997, eq. 2 (Leopold and Wolman 1960, as cited there, not opened), whose own small Maryland streams run 2.9 to 7.7 widths. Fernández and Parker 2021 (section 4.1.3) put the median at 9.7 widths for alluvial rivers and 10.8 for meltwater channels on ice, the latter from 5.4 to 37.6. That solution conduits keep the proportion is Deike and White 1969's, as remembered | **Second-hand**: the two later papers read 2026-12-24, Leopold and Wolman and Deike and White not opened. Nothing read measures a cave |
| Meander amplitude | 0.08 to 0.15 of the wavelength | chosen within what a sinuosity of 1.1 to 1.3 gives | chosen, said so |
| Phreatic loop amplitude | at most 1.2 m, and never past the member's margin | Ford and Ewers's states 3 and 4 (a well-fissured rock); the member's margin rules | chosen within the model |
| Scallop length | `22,500 nu / v`, nu = 1.307e-6 m2/s (water at 10 C); 0.59 m at the default 0.05 m/s | Curl 1966: the scallop Reynolds number on the mean velocity and the scallop's length is about 22,500 (Blumberg and Curl 1974 give 2,200 on the friction velocity; Thomas 1979 about 1,000 across many materials) | **Second-hand**: the constant read in a 2019 paper quoting it, Curl 1966 not opened; Curl 1974's refinement by conduit size is owed |
| Scallop depth | 0.12 of its length | **chosen**: it was carried as Blumberg and Curl 1974's flute profile, and no source opened gives it. What was read is for ice and is shallower: about 0.08 for scallops grown in a flume (Bushuk and others 2019, against the 0.02 an earlier theory gives), about 0.06 for mature ripples (Claudin, Durán and Andreotti 2017; Ashton and Kennedy 1972, as cited there, not opened). Limestone may differ; none was found measured | Not opened, 2026-12-24 (its abstract gives the Reynolds number, 2,200, and no depth) |
| Scallop asymmetry | steep on the upstream side, long on the downstream | Bushuk and others 2019, introduction (Curl 1966, as cited there, not opened): the steeper slope is the crest's lee side, which is the hollow's upstream wall; their own ice does the same. How much steeper (reaches of 0.42 and 0.78 of a length) is chosen | **Second-hand**: the sense read 2026-12-24 in the later paper |
| Hall's roof, stable span | a fixed beam of one bed: `L = sqrt(2 S t / (rho g))` | beam theory, below; White and White 1969 apply it to cave roofs | Derived; the application Read (White and White 2003 restate it) |
| Hall falls in | cover under 0.33 of the span | Hatzor, Wainshtein and Bakun Mazor 2010: caverns to 18 m span stand at a cover of a third of the span; a 40 m span shows partial collapse | Read |
| Breakdown's shapes | slabs a bed thick, blocks, chips | Davies 1949's classes, in White and White 2003 | Read |
| Pile's slope | 0.3 of the hall's height over 0.9 of its radius: a gradient of 0.2 across the short way at the built proportions (the height 0.6 of the short radius), **about 11 degrees**, and less along the long way; this page called it 30 until 2026-12-24 | not a repose angle. Crushed limestone gravel of 4 to 16 mm comes to rest at 34 to 36 degrees and gives way at 37 to 42 (Deganutti, Tecca and Genevois 2019, table 2); talus stands at 33 to 35 ([ground materials](ground-materials-grounding.md#where-the-substrates-lie)). The pile is a third as steep as either: a low mound, chosen | Read 2026-12-24 (the authors' institution's copy, © Science Press and Springer 2019); no source for a cave's own pile was found |
| Sediment fill | 0.22 of a tube's height | chosen: enough for a level floor a walker's width wide in a tube twice as wide as high | chosen, said so |
| Drips in rows 2.5 m apart | along the joints the water comes down | the largest columns usually stand in line under the ceiling's joints, where most water drips (US National Park Service, "Speleothems"). It is not every cave's rule: in a young porous limestone 1,649 stalactites fed by the rock's own pores were counted against 17 on fractures (Mahmud and others 2016). The 2.5 m is chosen | Read 2026-12-24, both; Hill and Forti 1997, a book, not opened |

### The beam

A bed of thickness `t` spanning a width `L`, held at both walls, carrying its own weight: the load
a metre is `w = rho g b t` for a strip `b` wide, the largest moment is at the walls, `w L^2 / 12`,
and the stress there is `6 M / (b t^2) = rho g L^2 / (2 t)`. It fails where that reaches the
rock's strength in bending `S`: `L = sqrt(2 S t / (rho g))`. A bed cut through by a joint or
dissolved off one wall is a cantilever, with moment `w L^2 / 2`, and `L = sqrt(S t / (3 rho g))`.
For limestone at `rho` = 2,650 kg/m3 and `S` = 10 MPa (a mid figure; published values run from 5
to 15), a 0.9 m bed spans 26 m fixed and 10.7 m as a cantilever. The solver's halls are 9 to 24 m
across the short way, inside the fixed beam's span and past the cantilever's: a hall is where the
roof is failing bed by bed, which is what its stepped ceiling and its pile say.

## The rules, by what the code cites

**Sinuosity.** A trunk's meander is about eleven of its widths long (Leopold and Wolman's
proportion for rivers, read through a later paper; that solution conduits keep it is Deike and
White's, not opened), its amplitude 0.08 to 0.15 of that; a feeder wanders 1.5 to 3 m about a line
within 26 degrees of the dip.

**Sumps.** The water table is base level. Where a passage's floor is under it there is water, and
where its roof is under it there is no air and no surface: a sump. The lowest trunk's head is taken
4 m under, across the beds where the member has the room and down dip where it has not, because a
branchwork's upstream end at base level is, as a rule, where the explorer stops.

**Halls.** A hall is where a roof is failing bed by bed (the beam, above): its span 13 to 18 m,
inside what Hatzor and others found standing; its ceiling stepped by the beds (2.2 times a wall's
ledge); its floor the pile, slabs a bed thick on a low cone of about 11 degrees. With less cover
than a third of its span it has stoped through to the ground, and the gap is found, not declared.
A hall is the one thing that leaves the soluble member: breakdown needs no solution.

**Speleothems.** In fractured rock dripstone stands under the joints the water comes down, so drips
are placed in rows across the passage at joints 2.5 m apart along it (chosen), a share of the joints
wet; a stalagmite
under a drip where the floor is dry, a column where the two meet, a low boss of flowstone where the
floor under the drip slopes and the water runs before it gives up its calcite. Shapes are
[caves.md](caves.md)'s.

## What is traded, and for what

- **Scallops shorter than 2.4 lattice spacings are not geometry.** At the default 0.25 m lattice
  that is 0.6 m, the scallop of a flow of 5 cm a second. A stream at 0.5 m/s cuts scallops 6 cm
  long, which a 0.25 m lattice cannot carry: those are the material's (a normal map on the
  limestone role), and the page says which role wants them.
- **One pattern.** A branchwork with loops from its levels and one bypass. Network mazes under a
  sandstone cap, anastomoses on a single parting and spongework are each a different layout rule.
- **The plan knows the ground only as heights.** A real cave's entrances are also where a stream
  sinks; the solver has no stream to ask (the channels generator is a neighbour's), so a feeder's
  head becomes an opening by cover alone.

## Surveys to lay the plan beside

The plan view and the long section `engine-content cave-plan` writes are drawn as a survey is:
passages at their width in plan, roof and floor in section with no vertical exaggeration. The
published ones to compare with, none of which could be opened that night: Blue Spring Cave,
Indiana, the standard branchwork (Palmer 1991, fig. 6); Crevice Cave, Missouri; the Flint
Ridge and Mammoth Cave levels in section (Palmer 1987); Ogof Ffynnon Ddu, Wales, for canyons down
dip into strike tubes. What to look for: tributaries meeting the trunk at acute angles pointing
downstream; trunks parallel to strike over hundreds of metres; levels at even heights in
section, joined by steep short passages.

## Sources

- Bushuk, M., Holland, D. M., Stanton, T. P., Stern, A., and Gray, C. (2019). Ice scallops: a
  laboratory investigation of the ice-water interface. *Journal of Fluid Mechanics* 873, 942-976.
  Read 2026-12-24 (the manuscript on an author's institution's site, no licence stated).
- Claudin, P., Durán, O., and Andreotti, B. (2017). Dissolution instability and roughening
  transition. arXiv:1710.10507. Read 2026-12-24.
- Curl, R. L. (1966). Scallops and flutes. *Transactions of the Cave Research Group of Great
  Britain* 7, 121-160. As cited in later papers (Bushuk and others 2019 among them), not opened.
- Curl, R. L. (1974). Deducing flow velocity in cave conduits from scallops. *NSS Bulletin* 36(2),
  1-5.
- Blumberg, P. N., and Curl, R. L. (1974). Experimental and theoretical studies of dissolution
  roughness. *Journal of Fluid Mechanics* 65, 735-751.
- Thomas, R. M. (1979). Size of scallops and ripples formed by flowing water. *Nature* 277,
  281-283.
- Deganutti, A. M., Tecca, P. R., and Genevois, R. (2019). The measure of friction angles for
  different types of granular material. *Journal of Mountain Science* 16(4), 769-777.
  doi:10.1007/s11629-018-5329-z.
- Deike, G. H., and White, W. B. (1969). Sinuosity in limestone solution conduits. *American
  Journal of Science* 267, 230-241.
- Dom, J. E., and Wicks, C. M. (2003). Morphology of the caves of Missouri. *Journal of Cave and
  Karst Studies* 65(3), 155-159.
- Fernández, R., and Parker, G. (2021). Laboratory observations on meltwater meandering rivulets on
  ice. *Earth Surface Dynamics* 9, 253-269. Read 2026-12-24 (CC BY 4.0).
- Ford, D. C., and Ewers, R. O. (1978). The development of limestone cave systems in the
  dimensions of length and depth. *Canadian Journal of Earth Sciences* 15, 1783-1798.
- Ford, D., and Williams, P. (2007). *Karst Hydrogeology and Geomorphology*. Wiley.
- Hatzor, Y. H., Wainshtein, I., and Bakun Mazor, D. (2010). Stability of shallow karstic caverns
  in blocky rock masses. *International Journal of Rock Mechanics and Mining Sciences* 47,
  1289-1303.
- Hill, C., and Forti, P. (1997). *Cave Minerals of the World*, 2nd ed. National Speleological
  Society.
- Lauritzen, S.-E., and Lundberg, J. (2000). Solutional and erosional morphology. In Klimchouk,
  Ford, Palmer and Dreybrodt (eds), *Speleogenesis: Evolution of Karst Aquifers*, National
  Speleological Society, 408-426.
- Leopold, L. B., and Maddock, T. (1953). The hydraulic geometry of stream channels and some
  physiographic implications. *US Geological Survey Professional Paper* 252.
- Leopold, L. B., and Wolman, M. G. (1960). River meanders. *GSA Bulletin* 71, 769-794. As cited in
  Rinaldi and Johnson 1997, not opened.
- Mahmud, K., Mariethoz, G., Baker, A., Treble, P. C., Markowska, M., and McGuire, E. (2016).
  Estimation of deep infiltration in unsaturated limestone environments using cave lidar and drip
  count data. *Hydrology and Earth System Sciences* 20, 359-373. CC BY 3.0.
- Palmer, A. N. (1987). Cave levels and their interpretation. *NSS Bulletin* 49, 50-66.
- Palmer, A. N. (1991). Origin and morphology of limestone caves. *GSA Bulletin* 103, 1-21.
- Palmer, A. N. (2007). *Cave Geology*. Cave Books.
- Rinaldi, M., and Johnson, P. A. (1997). Stream meander restoration. *Journal of the American
  Water Resources Association* 33(4), 855-866. Read 2026-12-24 (the authors' university's
  repository, open access under its deposit terms).
- US National Park Service, "Speleothems", *Caves and Karst* (nps.gov, page dated 2022-04-27).
- White, E. L., and White, W. B. (1969). Processes of cavern breakdown. *NSS Bulletin* 31(4),
  83-96.
- White, E. L., and White, W. B. (2003). Gypsum wedging and cavern breakdown: studies in the
  Mammoth Cave System, Kentucky. *Journal of Cave and Karst Studies* 65(1), 43-52.
