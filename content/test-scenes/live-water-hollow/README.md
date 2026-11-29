# live-water-hollow

A live domain of water over the scene's own ground, drawn and shaded: a source on a slope of bare soil fills a hollow, the hollow spills over its downhill lip, and the water runs down to the domain's open east edge and leaves. The bed is the drawn terrain (roadmap W211), the water body whose grid is the domain's draws the state (W192) and the resolve shades it as water (R265); this scene is where the three are seen together (W212, 2026-11-29). [water_live](../../../docs/subsystems/water_live.md#a-domain-over-a-scenes-own-ground) has the two blocks field by field.

## Watch it

From the repository's root, a release build, in a window. Once per checkout first, `build\msvc-release\bin\engine-content.exe matgen`: the ground's soil is one of its generated sets, which git ignores and no build step makes, and without them the load stops naming the missing image (the cases read the scene with its ground's materials removed, so they need none).

```powershell
build\msvc-release\bin\engine-view.exe --scene content\test-scenes\live-water-hollow\scene.json --camera-path content\test-scenes\live-water-hollow\camera.json --width 1280 --height 720 --lod 1e-30
```

The camera stands still on the downhill side, 13 m east of the hollow and 3.2 m up, looking west towards a late afternoon sun low over the ridge. The water's clock starts with the window; give it half a minute. `--lod 1e-30` asks for the finest level everywhere (the flag refuses 0): at the default level the grid's coarser clusters cut the hollow's surface into a ledge below its far shore, about one pixel in a hundred of the frame different, up to 176 codes; nothing in the scene can ask for the finest level of one body yet.

- **0 to 4 s**: the source, 2 m square on the slope 6 m beyond the hollow, gives 0.6 m³/s; its film runs down the slope and the hollow (the far pond) fills. The film on the slope does not show (below).
- **about 5 to 6 s**: the hollow is full and spills over its near lip (the dark band across the middle is the lip and the hollow's near wall).
- **6 to 12 s**: the spill runs down the trough towards you and reaches the open edge, the straight near side of the water, where it leaves the domain.
- **from about 12 s**: a steady state: the hollow full, a sheet running from the lip to the edge. By 20 s 4.05 m³ of the 12.0 m³ given has left.

A debug build's window may fall behind (the summary's `freezes`): use the release build. The water steps at the world's own rate; the window keeps running until it is closed.

**Known wrong in the picture** (2026-11-29, `msvc-debug` offscreen, 1280 × 720, the default rasterizer and `--raster rt`):
- The spill reads as a still, mirror-flat sheet rather than running water: the surface is the state's levels, smooth over 0.25 m cells, with no ripples, no flow lines and no foam, so nothing on it moves between seconds 12 and 20.
- The film the source sends down the slope is invisible (it fades to its bed under 3 cm, by design, and the bed it fades to shows no wetness), so the hollow fills from nowhere a viewer can see.
- The front's edge is a ragged line a cell wide while it moves, and the domain's own edges show: the open edge is a straight cut where the water stops, and the spill fills the trough to the domain's south wall in a straight line.
- The deep water of the hollow and its lip read dark, almost black, where muddy runoff would read brown.

## The ground and the domain

A waves terrain with no dunes, 161 points a side over 40 m (a 0.25 m grid, the domain's cell). A ridge along z at x = −12 m, 2 m high and falling to nothing 20 m away by its cosine profile, makes a slope that falls east; two low ridges along x at z = ±5 m (0.6 m high, 4.5 m wide) make a trough down it; a basin 3.5 m in radius and 0.65 m deep at the origin is the hollow, its downhill lip lower than its uphill one. One layer of the engine's generated soil (`engine-content matgen`'s `ground/soil`) covers it. The sky is the earth provider's at latitude 31.1°, day 100, and the terrain's `time` (61,200 s) puts the sun at 17:00 local solar time, low in the west-north-west.

The domain is 15 m by 8 m from (−8, −4), cells of 0.25 m (60 by 32), datum −0.5 m, Manning's n 0.04, `bed_from_ground`; a source of 0.6 m³/s over 2 m by 2 m at x = −7 to −5, z = −1 to 1 (16 cells); the east edge open at x = 7, the other three walls. No water at tick 0. The water body `hollow` is a grid on the domain's cells at a level of 0.5 m: the level its depth map of the ground is made at, within 2 m of the highest ground under the domain (water_live.md has the rule).

## What it does at the world's own rate

Measured on the RTX 5090 (`msvc-debug`, 2026-11-29, offscreen, 1,200 frames at 1280 × 720): the source gave 12.0000009 m³ over the card's 20.000001 s; 4.0507 m³ had left through the east edge, a third of it; the domain held 7.9493 m³ over 934 of its 1,920 cells, 0.51 m at the deepest; the account (held + out − sources − round-off) closed to 7.2e-7 m³ against its bound of 4.4e-3 m³; one sub-step every tick, no overrun, nothing dropped (the card chooses its sub-steps from the speeds it computes, two nearby tunings took two, and the margin to a second was not measured; the case allows two). The bed took 2.0 ms to sample (2,108 points of the grid), and the drawn grid's triangles lie within 5.5 mm of the terrain's own height function at the cells' centres (`bed_point_diff_max_m`). State hash `238cc9de24474e3f`, the same at 64 × 36.

## The cases

`apps/engine_view/tests/live_water_view_tests.cpp`:
- "a hollow on the scene's own ground fills, spills and leaves, counted": 1,200 frames offscreen at 64 × 36; the bed within 2 cm of the provider's surface, at most two sub-steps a tick, the body lifted, the source's volume against the discharge the scene states, at least a fifth of it out through the open edge and a hundred times the account's bound, the account closed, and two runs on one state hash.
- "a grid body that nothing lifts is said, not parked in silence": the same scene with its tier baked says on stderr and in the summary's `body_not_drawn` that the body is not drawn and why.

The captures, offscreen (each a flight of its own; `--raster rt` for the ray path):

```powershell
build/msvc-debug/bin/engine-view --scene content/test-scenes/live-water-hollow/scene.json --camera-path content/test-scenes/live-water-hollow/camera.json --offscreen --audio off --frames 1200 --capture-every 120 --width 1280 --height 720 --lod 1e-30 --capture hollow.png
```
