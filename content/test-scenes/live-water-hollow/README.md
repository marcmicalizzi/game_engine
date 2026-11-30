# live-water-hollow

A live domain of water over the scene's own ground, drawn and shaded: a source on a slope of bare soil fills a hollow, the hollow spills over its downhill lip, the run-off runs down a trough and collects in a wider, deeper pond at the slope's foot, and once the pond is full it sheds over its east rim, out of sight. The bed is the drawn terrain (roadmap W211), the water body whose grid is the domain's draws the state (W192) and the resolve shades it as water (R265); this scene is where the three are seen together (W212, 2026-11-29). It was reworked so no edge of the domain cuts water a viewer sees (W225, 2026-11-29, after the owner asked whether the hard cutoff in its first form was by design): [water_live](../../../docs/subsystems/water_live.md#a-domain-over-a-scenes-own-ground) has the two blocks field by field and the rule ("Where the water ends").

## Watch it

From the repository's root, a release build, in a window. Once per checkout first, the ground's soil: it is one of the engine's generated material sets, which git ignores and no build step makes, and without it the load stops naming the missing image (the cases read the scene with its ground's materials removed, so they need none).

```powershell
build\msvc-release\bin\engine-content.exe matgen --out content\materials\generated --role ground/soil
build\msvc-release\bin\engine-view.exe --scene content\test-scenes\live-water-hollow\scene.json --camera-path content\test-scenes\live-water-hollow\camera.json --materials content\materials --ddc ddc --width 1280 --height 720 --lod 1e-30
```

An installed copy outside a checkout is named by its own path in place of `build\msvc-release\bin\` and needs exactly these roots: it finds nothing by walking up from itself, so `matgen` refuses without `--out`, and engine-view finds no material sets without `--materials` and no derived-data cache without `--ddc`. `--lod 1e-30` asks for the finest level everywhere (the flag refuses 0): at the default level the grid's coarser clusters cut the pond's surface into ledges, and nothing in the scene can ask for the finest level of one body yet.

The camera stands still 7 m up on the east side of the pond, looking west up the slope towards a late afternoon sun low over the ridge. The water's clock starts with the window.

- **0 to 4 s**: the source, 2 m square on the slope 6 m beyond the hollow (the far end of the view), gives 0.6 m³/s; its film runs down the slope and the hollow fills. The film on the slope does not show (below).
- **about 5 to 6 s**: the hollow is full and spills over its near lip.
- **6 to 12 s**: the spill runs down the trough towards you and reaches the pond's far shore at the slope's foot.
- **12 s to about a minute and a half**: the pond fills, its shore spreading over the bowl. By 20 s all of the 12.0 m³ given is still in the domain and nothing has reached any edge; by a minute the pond is round, its far shore curved against the ground.
- **from between one minute and a minute and a half**: the pond is full and sheds over its east rim, below the bottom of the view, between two low banks and down a fall to the domain's open east edge behind the camera (1.6 m³ had left by 90 s, with 40.5 m³ standing in the pond); its shore creeps out a little further as its level rises to the head the outflow needs, and then stands. At five minutes 63.2 m³ is held, 49.3 m³ of it standing in the pond, 116.8 m³ has left by the open edge, and no water stands against any wall.

**No edge of the domain is in view at any time**: the side walls are 5 m beyond the pond's rim and 9 m beyond the trough, on ground the source's water never reaches, the west wall is 3 m uphill of the source, and the open east edge is 2 m behind the camera, the pond's outflow to it below the bottom of the view. If the source ran on past what a viewer watches nothing changes: the pond sheds what it is given. Nothing but `camera.json` and the captures holds the open edge out of sight: the case strips the camera path, and `edge_depth_m` is the end's state, not the run's deepest, so a change to the camera or the ground is checked by eye against the captures' frames.

A debug build's window may fall behind (the summary's `freezes`): use the release build. The water steps at the world's own rate; the window keeps running until it is closed.

**Known wrong in the picture** (2026-11-29, offscreen, 1280 × 720; the shading's faults are R271's):
- Nothing on the water moves: the pond and the run are mirror-flat, the run-off enters the pond with no ripple, foam or plume, and the run down the trough reads as a still, flat-sided sheet filling the trough's floor rather than running water.
- The colour: the pond reads a flat grey-green mirror of the sky and the deep hollow near black, where fresh run-off over bare soil is brown and turbid.
- The film the source sends down the slope is invisible (it fades to its bed under 3 cm, by design, and the bed it fades to shows no wetness), so the hollow fills from nowhere a viewer can see; the front's edge is a dark ragged line a cell wide while it moves.
- Not the water's: the terrain grid's own edge shows at the far left, where the ground ends against the flat plain beyond it, and from a minute on the bottom of the frame cuts the pond (the camera stands where the open edge's run stays out of view). At five minutes the pond's shore runs straight along the bank at z = −6 m at the frame's bottom right: the ground's bank, not an edge of the domain.

## The ground and the domain

A waves terrain with no dunes, 209 points a side over 52 m (a 0.25 m grid, the domain's cell). A ridge along z at x = −12 m, 2 m high and falling to nothing 20 m away by its cosine profile, makes a slope that falls east to its foot at x = 8 m; two low ridges along x at z = ±5 m (0.6 m high, 4.5 m wide) make a trough down it, ending at x = 5 m; a basin 3.5 m in radius and 0.65 m deep at the origin is the hollow, its downhill lip lower than its uphill one. At the slope's foot a second basin, 9 m in radius and 0.85 m deep at (13.5, 0), is the pond, and a broad basin 22 m in radius and 3.5 m deep centred at x = 40 m, beyond the terrain, lowers the pond's east rim by 0.29 m below the rest and falls on to the east; two low banks along x at z = ±6 m from x = 21 m (0.6 m high, 2.5 m wide) keep what the pond sheds between them. One layer of the engine's generated soil covers it. The sky is the earth provider's at latitude 31.1°, day 100, and the terrain's `time` (61,200 s) puts the sun at 17:00 local solar time, low in the west-north-west.

The domain is 36 m by 28 m from (−10, −14), cells of 0.25 m (144 by 112), datum −1.5 m, Manning's n 0.04, `bed_from_ground`; a source of 0.6 m³/s over 2 m by 2 m at x = −7 to −5, z = −1 to 1 (64 cells); the east edge open at x = 26 m, the other three walls. No water at tick 0. Filled to its spill level, the pond holds 26.8 m³ (the ground's own depression, from a flood of the bed's heights); it fills in about a minute. The water body `hollow` is a grid on the domain's cells at a level of 0 m (water_live.md has why any level within the map's range draws the same).

## What it does at the world's own rate

Measured on the RTX 5090 (2026-11-29, offscreen, 18,000 frames: `msvc-debug` at 64 × 36 and `msvc-release` at 1280 × 720 end on the same state hash, `57140ad60d764c7e`): over the card's 300.000016 s the source gave 180.0 m³; 116.8 m³ left through the east edge; the domain held 63.2 m³ over 4,202 of its 16,128 cells, 0.75 m at the deepest, 49.3 m³ of it standing in the pond; no water at the three walls and 8.2 cm crossing the open edge as the run ended (`edge_depth_m`); the account (held + out − sources − round-off) closed to 6.0e-4 m³ against its bound of 0.81 m³; one sub-step every tick, no overrun, nothing dropped. The bed took 23.0 ms to sample in `msvc-debug` and 6.3 ms in `msvc-release` (16,644 points of the grid), and the drawn grid's triangles lie within 7.8 mm of the terrain's own height function at the cells' centres (`bed_point_diff_max_m`). The pond's depth sets the step: one sub-step a tick held in trials while the deepest water stayed at 0.82 m or less at 0.25 m cells, and two were taken at 0.88 m (a basin 0.95 m deep), which is why the pond is broad and shallow and sheds rather than holding five minutes' water (180 m³ would need a pond some 30 m across at that depth).

## The cases

`apps/engine_view/tests/live_water_view_tests.cpp`:
- "a hollow on the scene's own ground fills, spills and leaves, counted": 18,000 frames offscreen at 64 × 36, five minutes of the world's ticks, the scene read without its ground's materials and its camera path; the domain live on the ground's grid, 144 by 112 cells, open on the east; the bed within 2 cm of the provider's surface; every tick stepped, none dropped, no overrun, at most two sub-steps a tick; the body lifted (no `body_not_drawn`); the source's volume, with what it still owes, against the discharge the scene states over the card's time; the summary's `pools` whose rectangles centre in the second basin's circle holding at least half the water the domain holds; `edge_depth_m` 0 at the west, south and north walls and above 0 at the open east edge; at least half the source out through the open edge, and at least a hundred times the account's bound; the account closed; and two runs on one state hash.
- "a grid body that nothing lifts is said, not parked in silence": the same scene with its tier baked says on stderr and in the summary's `body_not_drawn` that the body is not drawn and why.

The captures, offscreen (`--raster rt` for the ray path; five minutes is 18,000 frames):

```powershell
build\msvc-release\bin\engine-view.exe --scene content\test-scenes\live-water-hollow\scene.json --camera-path content\test-scenes\live-water-hollow\camera.json --materials content\materials --ddc ddc --offscreen --audio off --frames 18000 --capture-every 120 --width 1280 --height 720 --lod 1e-30 --capture hollow.png
```
