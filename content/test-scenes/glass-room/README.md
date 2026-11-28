# glass-room

**A lit room behind a front of glass** (roadmap R235, [glass seen through](../../../docs/subsystems/renderer.md#glass-seen-through); the Toronto proof of concept's gap that a curtain wall was an opaque dark panel with no lit room behind it): the fixture of a thin-walled pane seen through, with nothing in it the through ray does not need. A sibling of [glass-street](../glass-street/README.md), whose cube it shares.

- **The street**: one unit cube (`pavement.gltf`, outward faces) scaled to a slab 60 m x 60 m, 0.2 m thick, its top at y = 0, roughness 0.9. It is also the room's floor.
- **The front**, the plane x = 2 from z = -3 to 3, 3 m high, three panes each a cube 2 cm thick and 2 m wide, so a through ray passes two faces of a pane:
  - **the clear pane** (`clear.gltf`, z -3 to -1): `KHR_materials_transmission` 1, base colour (0.92, 0.96, 0.95), roughness **0.06**;
  - **the curtain wall** (`opaque.gltf`, z -1 to 1): glass-street's glass, a dark dielectric with no transmission — the pane as it was drawn before R235;
  - **the tinted pane** (`tinted.gltf`, z 1 to 3): transmission **0.5**, base colour (0.55, 0.72, 0.9), roughness 0.06.
- **The room** behind it, 6 m deep and 12 m wide, so every view through a pane from the camera path meets the back wall, the floor or the roof: a **green** back wall (`green.gltf`, (0.08, 0.7, 0.12) at 0.9) at x = 8, white side walls, roof and front either side of the panes (`white.gltf`, 0.8 at 0.9), closed but for the panes, and a lamp of 400 cd under the roof (`lamps`).
- **The sky**: the sky capability's on day 140 at 43.65 N, drawn by the cases at 10:00 (`--time-of-day 10`), the morning sun from the east, behind the room.
- **The camera path** (`camera-path.json`): held at 1.6 m in the street 6 m from the front, looking square at it, for four seconds with a marker at frame 120.

The exporter's form of a pane — a roughness factor of 1 times a metallic-roughness map of 0.06 (metallic factor 0, as Blender writes glass; a metallic factor of 1 over the same map, whose B is 0, drew as a metal when the cases were written, which is not this fixture's question and is not mended by it), and its transmission from `transmissionTexture` as well as its factor — is written by the cases into their own scratch directory beside a copy of this scene (`systems/renderer/tests/surface_transmit_tests.cpp`), since the tree commits no binary asset. The scene is text, written by a scratch script outside the tree from the numbers above, and is under the repository's licence (Apache-2.0, the root `LICENSE`).

```powershell
build/msvc-release/bin/engine-view --scene content/test-scenes/glass-room/scene.json --offscreen --width 3840 --height 2160 --raster rt --shadows rt --audio off --time-of-day 10 --camera-path content/test-scenes/glass-room/camera-path.json --tunable renderer.glass.through=1 --benchmark room.jsonl
```