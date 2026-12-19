# live-water-far

Roadmap W241: what a live grid body drawn at its finest level costs at a distance, and the scene the
fitted levels are judged on ([live-grid-levels](../../../docs/experiments/live-grid-levels.md)).

A still lake in a bowl 4 m deep: one live domain of 256 x 256 cells of 0.5 m (128 m a side, the most
cells a drawn grid body holds, `water::k_max_vertices`), its bed from the scene's own ground, water
standing at 3.5 m over the datum, and a grid body whose grid is the domain's. The state is at rest,
so every frame draws the same surface. The terrain carries no material, so the scene loads on a
clean checkout with nothing fetched or generated.

`camera.json` stands 120 m from the lake's centre, 15 degrees over its level. The measurement flies
the same pose at 30, 120, 480 and 1,920 m, with the body and with the scene's `water` block taken
out (the domain still steps, so the step's cost is on both sides), offscreen at 3840 x 2160.

To look at it (offscreen; `$out` a folder of yours):

```
engine-view --scene content/test-scenes/live-water-far/scene.json --offscreen --audio off --frames 60 --width 960 --height 540 --capture $out/lake.png
```