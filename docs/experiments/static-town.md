# The static town: what several thousand distinct static meshes cost to load

Roadmap W433, 2026-12-25. The scenes the tree flies are a generator's or a handful of files
([the static-asset world](static-asset-world.md) places five meshes sixty times). What a town of
authored pieces costs before its first frame is another thing: a file read, a content build, a cache
entry and an upload **a mesh**, thousands of times. Two open rows rest on such scenes and none was the
tree's own: launch memory ([the residency design](residency-manager-design.md), W47) and geometry
streaming over thousands of authored meshes (W202). This page is the scene, the script that measures
it, and the place its figures go. **Nothing on it has been measured yet (2026-12-25).**

## Running it

```powershell
pwsh tools/static-town.ps1                      # 4,000 meshes, three timed loads at 4K, traced
pwsh tools/static-town.ps1 -PageBudgetPct 25    # the same scene with its geometry streamed
```

The script writes the kit, builds it into a derived-data root of its own, and loads the scene offscreen
under one GPU lock; its header has every step and flag. The kit goes to `town-kit\<meshes>-<seed>` in
the local folder ([machine paths](../ci/machine-paths.md)) and is refused inside the repository. By
arithmetic 4,000 meshes are about 400 MB of glTF, so a whole kit is left as it is on the next run.
Each run leaves a `result.json`:

| Figure | Field | Read from |
|---|---|---|
| Load time | `load_ms_median`, each in `loads` | the startup trace, `gpu_scene` less `main` |
| Peak commit | `memory.peak_commit_mib` | the memory report's `exit`, the process's own peak; Windows, null elsewhere |
| Standing device bytes | `memory.scene_device_mib`, by kind in `place` | the memory report's `exit`, the scene's count |
| The allocator's blocks | `memory.device_blocks_mib` | the same, `device-local blocks` |

The time and the memory come from different runs, because the memory report logs large blocks with
their stacks as the load makes them. The load timed is a second start: the pipelines are cached and
the files have been read. A path flight has no `first_frame` milestone, so the first picture is not
in the time.

## A mesh

`engine-content town-kit` writes them, by the rule `static-kit` follows (products, sums, `floor` and
square roots alone), so a seed is the same files from every toolchain. Mesh `i` depends on the seed
and on `i` only: a kit of 12 is the first 12 of the kit of 4,000, which is what the tests hold.

Each is the closed surface of a box on a lattice of whole cells, with courses, a slow noise and
recessed panels, dealt to two to five material parts: a body, a plinth with a straight or a stepped
top edge, a cap that may turn over the top edge, panels, and a trim round them. **A position is a
function of its lattice point alone**, so parts that meet write the same floats, and the test asks only
that the whole be closed, whatever the parts are. The borders are straight, stepped and closed loops,
inside a smooth face and along hard edges.

Every mesh has its own geometry and its own material factors. Eight 256-texel pictures are shared by
all of them: a town's pieces share their sets, and a picture a mesh would measure texture bytes.

## The spread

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

## The scene

Every mesh is placed once, on a flat ground mesh, in blocks of a hundred 96 m by 48 m with streets of
12 m between. A hundred meshes hold the shares exactly, so every block has every class and a
neighbourhood costs what any other does, which is what a stage that loads by neighbourhood needs. The
path runs along the middle street at eye height and then rises over the whole.

What it does not have: instancing, distinct textures, alpha-tested parts, tiles, bodies. Each would be
a figure of its own beside this one.
