# live-water-hollow-film

[live-water-hollow](../live-water-hollow/README.md) with a second, thin source: thin live water (roadmap R273) judged where it is a film. The hollow's source of 0.6 m³/s makes a stream 12 cm deep in its trough, which is R274's surface to draw; the owner's answer of 2026-12-14 judges R273 on a thin second source on the slope instead, with the run's margins and its first seconds ([the run's regime](../../../docs/experiments/live-water-track-regime.md), "The fixture"). Added on 2026-12-16.

## What differs from the hollow

One source more: 1.5 litres a second over a strip 0.5 m by 3 m at x = −8 to −7.5 m, z = 7.5 to 10.5 m (the domain's [2, 21.5] to [2.5, 24.5]), on the slope north of the trough's north bank. That is 0.5 litres a second for every metre of width, in the range of a spring's run-off over bare soil (10⁻⁴ to 10⁻³ m²/s). By Manning on the slope's steeper part (about 0.15 at n 0.04) it runs about 2.7 mm deep at about 0.19 m/s, a Froude number about 1.15, *derived* and not yet read from the state: a sheet whose lobe the resolve widens to σ about 0.05 (a roughness about 0.23 over the body's 0.06, [water](../../../docs/subsystems/water.md#thin-live-water-on-the-ground)), where the hollow's stream takes nearly the broken front's 0.25. The policy kinks at Froude 1 (its slope 0.015 under it, 0.235 over it), so a sheet near critical moves between a glassy and a blurred lobe as its local slope moves: expect it patchy along the sheet, by the policy's shape. The sheet runs east down the slope, outside the trough, and joins the pond at the slope's foot. The camera stands 2.5 m up at (2, 13), downhill and north of the sheet, looking west up it towards the low sun, so the sun's lobe on the sheet is in view; the hollow and its stream lie to the left, south of the view's line (what of them the frame holds was not read).

Everything else (the ground, the domain, the hollow's source, the water body, the sky) is the hollow's; its page has them, and its cases do not read this scene.

## Watch it

From the repository's root, a release build, in a window, the ground's soil made once per checkout as the hollow's page says:

```powershell
build\msvc-release\bin\engine-view.exe --scene content\test-scenes\live-water-hollow-film\scene.json --camera-path content\test-scenes\live-water-hollow-film\camera.json --materials content\materials --ddc ddc --width 1280 --height 720
```

The sheet's front leaves its strip at once and runs down towards the camera over the first seconds. With `--tunable renderer.water.live_relief_mm=6` the film's knee is the soil's relief (a stand-in for every layer, off by default) in place of 2 mm, so a sheet thinner than the grains stand is drawn as wet ground and not yet as water: the look the owner asked to see before it is kept. With it on, the water body's own pixels keep the 2 mm knee (they sample no ground), so where the mesh's water meets the ground's sheet the two hand over at different depths: a seam between 2 mm and the relief, the switch's and not the scene's.

**Not yet looked at.** Neither the sheet's depth and speed nor its picture had been read when this page was written; the first flight's captures and summary are what to read first.
