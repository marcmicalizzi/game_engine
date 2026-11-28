# glass-reach

**A glass front and the towers it reflects that the camera cannot see** (roadmap R257, [what a reflection can see when the eye cannot](../../../docs/experiments/reflection-reach.md); the owner's observation on the Toronto proof of concept's glass, 2026-11-27: the cull in the mirror). The fixture `systems/renderer/tests/reflect_reach_tests.cpp` counts the defect on.

- **The plaza** (`pavement.gltf`, glass-street's unit cube): a slab 272 m x 260 m, 0.2 m thick, its top at y = 0, roughness 0.9.
- **The glass front** (`glass.gltf`, glass-street's): a wall 30 m high and 180 m long whose face is the plane x = 10 (z from -60 to 120), roughness **0.06**, base colour (0.04, 0.05, 0.06).
- **The eye**: (0, 1.7, 0), 10 m from the front. The case turns it through headings of 0, 15, 30, 45, 60 and 75 degrees from the front's normal towards +z, 10 degrees up, a 60-degree field at 480 x 270; the camera path holds the 30-degree heading.
- **The towers**, concrete at roughness 0.8, each a box **authored in metres** and placed unscaled (an exporter's building, not a scaled cube: the cull tests a scaled instance by its mesh's sphere times its largest scale, so a unit cube scaled to 16 x 60 x 16 m is a sphere of 52 m and reaches the eye from 40 m), named by where they stand from the eye, azimuth from +x towards +z:
  - 6 x 12 x 6 m at 20 m, azimuth 230: inside the eye's shell (32 m), so in every frame's structures;
  - 6 x 12 x 6 m at 40 m, azimuth 180: behind the eye, past the shell;
  - 16 x 45 x 16 m at 100 m, azimuth 150; 30 x 80 x 30 m at 250 m, azimuth 160: behind the eye, far past it;
  - 10 x 30 x 10 m at 60 m, azimuth 100: beside the eye, in the view from a heading of about 38 degrees (its sphere touches the frustum) and out of it below;
  - a block 8 x 30 x 8 m at 25 m, azimuth 120 (inside the shell), hiding from the eye a tower 16 x 45 x 16 m at 200 m on the same azimuth, which is in the view at 75 degrees.
- **The sky**: the sky capability's on day 140 at 43.65 N, as glass-street's; the case draws it at 10:00.

The glass and the plaza are glass-street's files with their generator line changed; the towers were written by a scratch script outside the tree from the sizes above (24 vertices, 12 triangles, one cluster each). Written for this repository and under its licence (Apache-2.0, the root `LICENSE`).

```powershell
build/msvc-release/bin/engine-view --scene content/test-scenes/glass-reach/scene.json --offscreen --width 3840 --height 2160 --raster rt --shadows rt --audio off --time-of-day 10 --camera-path content/test-scenes/glass-reach/camera-path.json --tunable renderer.reflect.shell_m=256 --benchmark reach.jsonl
```
