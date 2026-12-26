# Which of two ground tiles carries the seam between them

2026-12-22, roadmap W20; built 2026-12-25, its cases with no device green and the bench run the same day.
**Nothing is drawn on a card or flown: every figure but the bench's and one flight's counts is derived
from the code or quoted from the page named beside it.**

A world tile's mesh depends on the tiles round it: where it meets a coarser one, its edge keeps only the
coarser lattice's points ([renderer](../subsystems/renderer.md#the-ground-from-the-worlds-tiles)). So
the **finer** tile, the dear one, is built again whenever a coarser neighbour, a cheap one, changes. The
question is whether the coarser tile should carry the seam instead, and the first thing to know is how
dear the dear one is.

## The bench

`renderer.terrain_tile.heights`, `renderer.terrain_tile.mesh` and `renderer.terrain_tile.dag`
(`systems/renderer/bench/terrain_tiles_bench.cpp`, no device): one 64 m tile at 8, 16, 32, 64, 128 and
256 cells a side, its three parts apart, on one thread, as `TerrainTileSet::build_tile` runs them.

```powershell
tools/dev.ps1 bench -Preset msvc-release -Filter 'renderer.terrain_tile.*'
```

How to read it:

- **`mesh` plus `dag` is a tile's own cost.** `heights` is the bench's own ground, sines at each
  point: what asking for a window costs, and not what a provider's or a tile set's heights cost.
- **The comparison that decides W20 is 256 cells against 64**: `mesh` plus `dag` at 256 over the same
  sum at 64, medians, on a quiet machine. Those are a forest world's two inner rings on 64 m tiles
  (131,072 and 8,192 triangles), the pair the change is for. **Under four, the row stops**: turning the
  seam round trades one dear build for up to about five cheap ones, and with less than that between them
  there is nothing to win.
- The other pairs a world has, 64 over 32 and 32 over 16 on the endless desert's rings, are read and
  written here beside it. Four times the triangles is what separates them, so a cost in step with the
  triangles gives four and one with a fixed part gives less; they say how little the desert gains, and
  they stop nothing.
- A smoke run builds every row at 32 cells or under, so its figures mean nothing.

| cells | heights | mesh | dag | mesh + dag over half as many cells |
|---:|---:|---:|---:|---:|
| 8 | 42.53 us | 5.11 us | 310.03 us | |
| 16 | 133.18 us | 18.59 us | 1.760 ms | 5.64 |
| 32 | 444.03 us | 71.81 us | 8.178 ms | 4.64 |
| 64 | 1.603 ms | 282.15 us | 30.418 ms | 3.72 |
| 128 | 5.930 ms | 1.123 ms | 121.247 ms | 3.99 |
| 256 | 22.441 ms | 4.854 ms | 482.403 ms | 3.98 |

Medians, 2026-12-25, `msvc-release`, each row's spread under 2 %. The harness recorded other processes on
11.8 % of the CPU and the card idle at these rows, so the times are upper bounds.

**256 cells against 64 is 15.87** (`mesh` plus `dag`, 487.26 ms against 30.70 ms), over the four the row
asks for, so it goes on. The cost is in step with the triangles, sixteen times as many, and nearly all
of it is the cluster DAG's. On the endless desert's rings 64 over 32 is 3.72 and 32 over 16 is 4.64.

## The rule

`renderer.terrain.seam_coarse_side`, off ([ADR-0092](../adr/0092-between-two-rings-the-coarser-tile-carries-the-seam.md)).
Between two rings the finer tile keeps its whole edge. The coarser tile's edge cells are split at the
finer one's vertices, each into a fan from the cell's opposite corner. A corner cell with two such edges
on one triangle takes the cell's other diagonal, so that each edge has a triangle of its own.

**A fan's vertices are the finer level's.** Every vertex on such an edge names the finer level in its rest
normal, and the pool's terrain stage draws it from that level's description. Read, not run: the stage
finds the lattice point from the vertex's rest position by the *named* level's spacing, so it needs no
change to draw a finer level's point than it did for a coarser one's.

**What the fans are drawn within.** A tile's clusters are culled within a padding: how far a level's field
stands from the heights its tiles were built from. A fan's points are on none of the coarser tile's own
lattice, and the finer level's field draws them, so nothing measured them. Each fanned edge therefore
keeps its own heights (`TerrainFanRest`), and the finer level's padding takes them in; a rebuild says that
level moved, which has it measured again. On still ground the difference is zero either way.

**What a slot holds.** A tile with fans on four sides is the largest its ring can have, and the first
layout need not hold one. The set builds one for its size, with the edge's own heights drawn straight
between its points: a tile set built ahead may not hold the finer lattice there.

**How fine a ring's tile may have to go.** To the ring inside it, and further in where that ring is thinner
than a tile. A world held back by its budget can leave a tile more rings behind than that. No slot was sized
for it, so there the finer tile drops its edge, as it does with the switch off, on both sides of that border.

### With whole far tiles

The two switches meet only at a corner, and neither reads the other:

| `far_whole_tiles` | `seam_coarse_side` | ring to ring | ring to far level | a corner |
|---|---|---|---|---|
| off | off | the finer tile drops its edge | the ring's tile drops its edge onto the far tile, which is cut where rings draw | the coarsest |
| on | off | the finer tile drops its edge | the same, onto a far tile that is whole | the coarsest |
| off | on | the coarser tile has fans | as with both off | the coarsest with a far level round it, else the finest |
| on | on | the coarser tile has fans | as with whole far tiles alone | the coarsest with a far level round it, else the finest |

A far tile never has fans and never meets a ring's with them: it is the dearer of the two there, 512
triangles against an outer ring's 128 on the endless desert.

## What it should save, derived

A forest world's crossing: the innermost ring at 131,072 triangles a tile, the next at 8,192. **What it is
today was recorded** on that world's walk (T137, 2026-11-14): four to six tiles and 14 to 27 MB a rebuild
([renderer](../subsystems/renderer.md#what-a-frame-waits-for)). The rest is derived from the triangles of two
tiles and the number of tiles round a border, **none of it measured**.

| a tile entering the innermost ring | the finer side carrying | the coarser side carrying |
|---|---:|---:|
| tiles built | 4 to 6 large | 1 large and up to about 5 small |
| triangles | 524,000 to 786,000 | about 172,000 |
| bytes to the card | 14 to 27 MB | about 4 to 6 MB |

- **Counted, with no device** (2026-12-25, `terrain_tiles_tests.cpp`: small rings, 60 rebuilds of a
  straight flight): the ring tiles built again for a coarser neighbour alone go from 436 to none, those for
  a finer one from 224 to 1,128, and all the rings' tiles built from 2,512 to 2,980. So the change builds
  **more** tiles, and it is worth making only where the ones it saves are the dear ones.
- A tile **leaving** that ring should build no large tile at all.
- **The entering rebuild's wall should not fall** where there are workers enough: the tiles are built side
  by side and the longest is one tile on one thread.
- **It adds triangles to every frame**, about 6,000 over the desert's layout and 5,000 over the forest's,
  on edges locked at every level of the DAG. Locked edges can also leave a coarse level with more clusters
  than the triangles alone say, which is why the flight reads pairs and not triangles.

## What decides the switch

One flight in two worlds, off and on: a walker's crossing of a world with 64 m tiles and rings of 256, 64, 32
and 16 cells, at 1.4 m/s over 360 m, and the endless desert. No committed scene has the first. Read the
frames whose `terrain.wait_ms` passes 50 and their sum, `chunk_upload_bytes` a crossing, the visible pairs,
`clas`, `trace` and `total`, and on the desert `rebuild_ms`. **It stays off** if either holds:

- the walk's summed `terrain.wait_ms` falls by less than a third;
- the visible pairs rise by more than 1 % on either world.
