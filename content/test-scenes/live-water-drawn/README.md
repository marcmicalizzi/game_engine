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

The body draws at its finest level at any LOD (W226, 2026-11-30): its rest pose is parked flat, so
its file is built at one level, and the body's ids at the default level are those at --lod 1e-30
(`apps/engine_view/tests/live_water_lod_tests.cpp`, on this scene one second into the break).
