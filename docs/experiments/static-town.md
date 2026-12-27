# The static town: what a town of static meshes costs to load

Roadmap W433, 2026-12-25. The scenes the tree flies are a generator's or a handful of files
([the static-asset world](static-asset-world.md) places five meshes sixty times). What a town of
authored pieces costs before its first frame is another thing: a file read, a content build, a cache
entry and an upload **a mesh**, thousands of times. Two open rows rest on such scenes and none was the
tree's own: launch memory ([the residency design](residency-manager-design.md), W47) and geometry
streaming over thousands of authored meshes (W202). This page is the scene, the script that measures
it, and the place its figures go. **Nothing on it has been measured yet (2026-12-27).**

**Two settings**, because a town's shape and the import path's ceiling are not one scene:

| Setting | Distinct meshes | Placed | Parts a mesh | Pictures | What it presses on |
|---|---:|---:|---|---|---|
| `ceiling`, the default | 4,000 | 4,000 | 2 to 5 | 8, 256 texels | files, builds, cache entries, records: 20 to 40 times the distinct meshes a town plans |
| `town` | 150 | 5,010 | 10 to 14 in a house | 83, 2,048 texels | placed copies, material parts, texture bytes |

**The town's pictures have never been written at 2,048 texels** (2026-12-27). That side is the
script's; the command's own is 256, and the town's tests, its pinned kit and the run this page takes
its counts from use 16. The meshes are the same at any side, so the counts hold; what the pictures cost to
write, build and load at full size is not known. By arithmetic, 83 of them are at most 1.3 GiB of raw
texels.

**The viewer has loaded the ceiling only** (2026-12-27). The one `engine_view` case that loads a kit on
a card takes five meshes of the ceiling's setting and their ground, and it has not been seen red. The
town has been written and built by the content build's tests, never loaded: its normal and surface
pictures and its copies have not been through a load.

A mesh, its parts and its materials depend on the setting, the seed and the mesh's index alone, so in
either a small kit is the start of a larger one.

## Running it

```powershell
pwsh tools/static-town.ps1                      # 4,000 meshes, three timed loads at 4K, traced
pwsh tools/static-town.ps1 -Setting town        # a town's shape: 150 meshes placed 5,010 times
pwsh tools/static-town.ps1 -PageBudgetPct 25    # the same scene with its geometry streamed
```

The script writes the kit, builds it into a derived-data root of its own, and loads the scene offscreen
under one GPU lock; its header has every step and flag. The kit goes to
`town-kit\<setting>-<meshes>-<seed>` in the local folder ([machine paths](../ci/machine-paths.md)) and
is refused inside the repository. By arithmetic 4,000 meshes are about 400 MB of glTF, so a whole kit
is left as it is on the next run: one whose `kit.json` has the version, setting, count, seed and
picture side asked for. Each run leaves a `result.json`:

| Figure | Field | Read from |
|---|---|---|
| Load time | `load_ms_median`, each in `loads` | the startup trace, `gpu_scene` less `main` |
| Peak commit | `memory.peak_commit_mib` | the memory report's `exit`, the process's own peak; Windows, null elsewhere |
| Standing device bytes | `memory.scene_device_mib`, by kind in `place` | the memory report's `exit`, the scene's count |
| The allocator's blocks | `memory.device_blocks_mib` | the same, `device-local blocks` |
| The machine beside a load | `state_before`, `state_after` and `quiet`, each in `loads` | the runs' `machine_state` |
| Whether the kit was there already | `kit_kept` | `town-kit`'s own line |

The time and the memory come from different runs, because the memory report logs large blocks with
their stacks as the load makes them. The load timed is a second start, which the record says
(`loads_are`): the pipelines are cached and the files have been read. A path flight has no
`first_frame` milestone, so the first picture is not in the time.

**The states bracket a load; they are not taken in it.** `engine-view` waits for a quiet machine and
samples it after the scene is on the device, so a run's own `quiet` is of the flight that follows its
load. The runs go one after another, so a load stands between the end of the run before it and the
start of its own flight: those two samples are recorded, and the load counts as quiet only when both
runs say so. Work that came and went inside one load is seen by neither.

## A mesh

`engine-content town-kit` writes them, by the rule `static-kit` follows (products, sums, `floor` and
square roots alone), so a seed is the same files from every toolchain. Twelve meshes of each setting
are pinned: MSVC and Clang in debug and GCC in release made the same bytes on 2026-12-27, and MSVC in
release, which the script measures with, has not been asked. Mesh `i` depends on the seed and on `i`
only, so a kit of 12 starts the kit of 4,000; the tests hold it by comparing a kit of 5 with the first
5 of a kit of 12, and in the town setting a kit of 3 with one of 12.

Each is the closed surface of a box on a lattice of whole cells, with courses, a slow noise and
recessed panels, dealt to two to five material parts: a body, a plinth with a straight or a stepped
top edge, a cap that may turn over the top edge, panels, and a trim round them. **A position is a
function of its lattice point alone**, so parts that meet write the same floats, and the test asks only
that the whole be closed, whatever the parts are. The borders are straight, stepped and closed loops,
inside a smooth face and along hard edges.

**As written, a mesh is one glTF mesh with a primitive a part, and the parts share positions, not
vertices.** Each part has its own vertices and its own indices, so a border's vertex is there once in
each part that meets at it, and once a face of the box where the border runs along an edge. The copies
have the same position to the bit, and inside a face the same normal; no index names another part's
vertex. So whatever welds the parts or locks their borders has to match them by position.

In the ceiling every mesh has its own geometry and its own material factors, and eight 256-texel
pictures are shared by all of them: a town's pieces share their sets, and a picture a mesh would
measure texture bytes.

**A house of the town** has ten parts always: the upper wall, the plinth, the roof, the windows and
their frames, the ground storey, the eaves, the door, the corner stones and the band between the
storeys. Four more are drawn: the door's surround, another wall on the two ends, a ridge and a damp
foot along the back. All four stand in 15 % of the houses and three of them in 60 %, so most houses
have 13 parts. It is still the box on its lattice, a flat roof included: what is asked of it is its
parts, their borders and its triangles, not its looks.

## The ceiling's spread

Chosen, with no survey behind it: many small pieces and few large ones, with most of the triangles in
the large. The small half costs records, files and lookups; the large tenth costs bytes. An octave of
the class's range is picked evenly, then a place in it, and the lattice rounds to whole cells.

| Class | Share | Triangles aimed at | Size | Parts |
|---|---:|---:|---|---|
| fitting | 45 % | 256 to 1,024 | 0.2 to 1.2 m | 2 to 3 |
| element | 30 % | 1,024 to 4,096 | 0.4 to 2.6 m | 3 to 4 |
| bay | 18 % | 4,096 to 8,192 | 3 to 6 m wide, 0.3 to 0.6 m deep | 4 to 5 |
| shell | 7 % | 8,192 to 32,768 | 4 to 12 m | 5 |

The mean aimed at is about 3,350 triangles, 13 million for 4,000 meshes. The forest staging's load is
13,064 meshes of 3,760 on average ([the residency design](residency-manager-design.md)), so the mean is
of a real load's size.

## The town's spread

From one town in the making, the forest proof of concept's, as its author gave the figures
(2026-12-25). **Counted** on its finished street corner, 18 meshes placed 86 times: houses of 5,306 to 21,631
triangles, the middle one about 10,400, holding 93 % of the distinct triangles and 94 % of the placed
ones; 10 to 14 material parts a house, most of them 13; the smallest piece, a lantern, 146 triangles;
28 materials from 50 pictures of 2,048 texels, in 12 families whose colours share a normal and a
surface picture. **Planned** for the whole of it, an estimate and no survey: 100 to 200 distinct
meshes, of them 40 to 60 house designs, perhaps up to 120 with reseeded variants, 10 to 20 landmark
pieces and 20 to 40 small ones; 1,503 ordinary buildings, and 3,000 to 6,000 instances with the
street's furniture; landmarks of up to 50,000 to 150,000 triangles; 1 to 2 million distinct triangles,
and about 15 million placed, 1,500 houses of 10,000; 15 to 25 families and 60 to 100 pictures.

The spread below follows those figures where there is one. **Chosen, with no source behind them**: every
size in metres, the small pieces' upper bound of 600 triangles and their 117 copies each, the
landmarks' lower bound of 18,750 triangles, the draw of a triangle count, which takes each octave of a
class's range as often as the next and then a place in it (two octaves for a house or a small piece,
three for a landmark), and the shares of houses with 14, 13, 12, 11 and 10 parts, but for 13 being the
commonest.

| Class | Of 150 | Placed, each | Placed | Triangles aimed at | Size | Parts |
|---|---:|---:|---:|---:|---|---|
| house | 115 | 13 | 1,495 | 5,300 to 21,200 | 6 to 12 m | 10 to 14 |
| landmark | 5 | 1 | 5 | 18,750 to 150,000 | 10 to 30 m | 10 to 14 |
| small | 30 | 117 | 3,510 | 150 to 600 | 0.3 to 3 m | 2 to 4 |

As the default seed writes it, that is 1.81 million distinct triangles, 81 % of them the houses', and
20.6 million placed, 92 % the houses'; the houses run from 5,420 to 20,960, and 92 of the 120 houses
and landmarks have 13 or 14 parts.

**Where it departs from the plan.** It places over a third more triangles than the 15 million planned:
its houses average 12,700 triangles where the plan reckoned 10,000, and the small pieces and the
landmarks add 1.6 million. Its 115 house designs are the plan's upper end, about twice its 40 to 60
without variants. The landmarks are fewer than planned: at this size each is worth five houses, and
ten of them would take a third of the distinct triangles, which the corner's figures give to the
houses. The five already bring the houses' share of the distinct triangles to 81 %, against the 93 %
counted on a corner that has none.

**The town's pictures** are 18 families in 47 colours: a picture a colour, and a normal and a surface
picture (occlusion and roughness) a family, 83 in all, each drawn in code. **83 are written and the
scene names 80**, in 17 families: the three of `paving` are named by no material, since no part takes
that family and the ground is of `cobble`. A material has no factor of its own, so two houses that
draw one colour of one family name the same material and the same three files. A house's parts take a
material each, no two the same.

## The scene

In the ceiling every mesh is placed once, on a flat ground mesh, in blocks of a hundred 96 m by 48 m with streets of
12 m between. A hundred meshes hold the shares exactly, so every block has every class and a
neighbourhood costs what any other does, which is what a stage that loads by neighbourhood needs. The
path runs along the middle street at eye height and then rises over the whole.

In the town the houses stand on plots of 16 m, two rows of eight back to back to a block, with streets
of 8 m; the small pieces stand before them, and the landmarks in lots behind the last block. The copies
go round the meshes, so 115 plots in a row hold every design once. The path is the same.

What neither has: alpha-tested parts, tiles, bodies. Each would be a figure of its own beside these.
The ceiling has no instancing and no texture bytes to speak of, which is what the town is for.
