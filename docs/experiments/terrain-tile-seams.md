# Which of two ground tiles carries the seam between them

2026-12-22, roadmap W20. **Written as text: nothing here was built, run or flown, and every figure is
derived from the code or quoted from the page named beside it.**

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
| 8 to 256 | not run | not run | not run | not run |
