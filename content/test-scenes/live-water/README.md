# live-water

A dam break in a closed basin, the first scene with a live domain of water (roadmap W191,
[water_live](../../../docs/subsystems/water_live.md#a-scenes-domain)): 192 by 128 cells of
0.25 m, walls on every edge, 0.4 m of water behind a dam along the western 12 m and a block 1 m
high in the middle. The dam is gone at tick 0. The front (about 2√(g·0.4) ≈ 4 m/s on the dry bed,
Ritter's solution) reaches the block at about 3 s and the eastern wall at about 9 s, so the
interesting part is inside the first ten seconds; at that depth the step rule takes one sub-step
a 60 Hz tick (the summary's `most_substeps` says so on each run).

```powershell
build/msvc-debug/bin/engine-view --scene content/test-scenes/live-water/scene.json --offscreen --frames 600 --width 320 --height 180 --audio off
```

The summary line's `live_water` block reports the ticks stepped, their sub-steps, the ticks
dropped, and the water's volume at the end against tick 0's. Nothing draws the water yet (W192);
the terrain under it is there so the scene has a ground to look at.
