# pool-under-trees

A live pool under trees with a baked reach beside it: the forest proof of concept's camp stream in the engine's own terms, made for roadmap R410 (the resolve's cost over water between batch 94's binaries and batch 98's). It is [live-water-hollow](../live-water-hollow/README.md)'s ground, sky and live domain, with three changes: the pond is filled at tick 0 (a `water` region at 1.2 m over the datum, world −0.3 m, a little under the pond's spill), so the live pool stands from the first frame while the source's run comes down the trough into it; a baked reach of brook lies along the pond's north side outside the domain (one `water_channels` entry of five stations, live-water-mixed's brook moved to z = 16.5 m, its level 0.12 m); and eight of the grove's trees (`content/flora/`: three oaks, two tall spruces, three young ones) stand round the pond, two oaks leaning over its shore.

**It uses nothing newer than batch 94's binaries read**, so one file is flown by every kept binary from batch 94 on: the domain's open east edge is written in its version-2 form (`"open_east": true`), which the scene reader still takes (`LiveWater` version 4 tells the two by their keys). It names the engine's generated soil, so a fresh checkout runs `engine-content matgen --role ground/soil` once first, as live-water-hollow does.

## The views

Each a standing camera path, 600 s long, resampled by `--frames`:

- `camera-stream.json` (the scene's own): standing on the reach's far bank, the reach in the foreground, the live pool beyond it under the oak, looking south-west into the low sun.
- `camera-down.json`: 12 m over the pond's south shore, looking down on the live pool.
- `camera-dry.json`: up the bare slope to the west, a spruce in view and no water in the frame, though the slope's ground is inside the live domain's footprint.
- `camera-west.json`: west along the ridge's far side, everything in front of the camera west of the domain's edge: no water and no live domain in the frame.

## Flying it

As R410 flew it (the owner's settings; the kept binaries name every root, since they have no repository above them):

```powershell
<bin>\engine-view.exe --scene content\test-scenes\pool-under-trees\scene.json --camera-path content\test-scenes\pool-under-trees\camera-stream.json --ddc <ddc> --materials content\materials --offscreen --audio off --width 3840 --height 2160 --raster rt --shadows rt --tunable renderer.shadow.micromaps=true --tunable renderer.gi.mode=bounce --tunable renderer.gi.guide=true --tunable renderer.gi.memory=true --tunable renderer.reconstruction.accumulation=on --frames 300 --repeat 3 --warmup 240 --wait-quiet 20 --benchmark out.jsonl
```

What it measured is on [the resolve's rise between batch 94 and batch 98](../../../docs/experiments/resolve-rise-b94-b98.md).
