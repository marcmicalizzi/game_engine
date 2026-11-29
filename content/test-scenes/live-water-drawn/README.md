# live-water-drawn

The [live-water](../live-water/README.md) dam break with its water drawn (roadmap W192, first
slice; [water](../../../docs/subsystems/water.md#a-body-drawn-from-the-live-state)): the same
domain on flat ground at its datum, without the block (the drawn ground has no box, and a dry
vertex on the block would park 0.95 m above the floor), and a water body whose `shape.grid` is
the domain's grid, so the pool stands its every vertex at the bed plus the depth the state holds
each frame. First-order water from the reference's hydrostatic step: a front is smeared over
several cells.

```powershell
build/msvc-debug/bin/engine-view --scene content/test-scenes/live-water-drawn/scene.json --camera-path content/test-scenes/live-water-drawn/camera.json --offscreen --audio off --frames 300 --capture-every 60 --capture <out>.png --raster rt
```

At the default LOD the cluster DAG, fit to the flat rest pose, may draw a coarser cluster where the
state is samples apart; from this camera the picture shows the same surface and front as with
--lod 1e-30 (the leaves wherever a parent's error is above it; the flag refuses 0), though not
the same bytes. Farther away it coarsens: a grid that keeps its finest level is not built yet.
