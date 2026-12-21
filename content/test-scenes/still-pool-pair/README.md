# still-pool-pair

One still pool drawn twice, made for roadmap W373's pictures of the shore fade (`renderer.water.shore_fade`; [water](../../../docs/subsystems/water.md#the-shore)): `baked.json` draws it by a baked body and `live.json` by a live area at rest, and the two files are the same scene in everything else — ground, sky, trees, water and camera paths. The hollow is a basin 10 m in radius and 0.8 m deep in level ground, filled to 0.5 m at its deepest (level −0.3 m), so the waterline is 6.2 m from the centre and the shore shelves at about 1 in 8 there: the baked body's 2 m of fade is a band 2 m wide, about 0.24 m deep at its inner edge, which a viewer can see. No wind, no waves, no foam, no shore band (`wet_m` 0) and the water of the forest's hollow (the absorption and scattering of `still_pool_pair_tests.cpp`). Five of the grove's trees (`content/flora/`) stand on the far bank to be mirrored, under the low afternoon sun of [pool-under-trees](../pool-under-trees/README.md)'s sky, from the west and a degree south of it. The compass is the sky's: north is −z (`schemas/scene.schema`, the sky's pole), so east is +x and south +z, and the trees stand on the south and east banks. The sun, at 17:00 (terrain time 61200 s) on day 100 at latitude 31.1°: declination 23.44° sin(360° (284 + 100) / 365) = 7.5°, hour angle 15° (17 − 12) = 75°, so sin(altitude) = sin 31.1° sin 7.5° + cos 31.1° cos 7.5° cos 75° = 0.287 (16.7° up);
cos(azimuth from north) = (sin 7.5° − 0.287 sin 31.1°) / (cos 16.7° cos 31.1°) = −0.021, 91.2° from north on the afternoon side: west, 1.2° to the south, the direction (−0.958, 0.287, 0.020).

**The live pool is at rest by construction**: a domain 24 m square at 0.25 m cells over the hollow, its edges closed and no source, its first water a region flooded from a seed at the hollow's centre to the baked body's level at tick 0 (W371's `seed`), as the settled arm of `still_pool_settled_tests.cpp` makes it and holds it at rest, drawn through a grid body on the domain's cells.

It names the engine's generated soil, so a fresh checkout runs `engine-content matgen --role ground/soil` once first. The scene names the soil by a path relative to its own file, `../../materials/generated/ground/soil/`, so it reads the checkout's `content/materials` whatever `--materials` says. No test case loads this scene: it is for pictures, and its soil is git-ignored.

## The views

Each a standing camera path, 600 s long, resampled by `--frames`:

- `camera-across.json` (the scene's own): across the pool from its north-west shore at standing eye height, towards the far shore to the south-east — the fade's band on the far side, seen at a grazing angle, against its trees' reflection.
- `camera-waterline.json`: along the near waterline from the west shore, northwards along the north shore's shelf — the band running away from the eye, where the change from the shelf's bed to the mirror is read along its length.
- `camera-shelf.json`: down on the near shelf from 3.5 m over the north shore — the bed in view through the shallows, where the fade weighs the top against the light from the bed at a steep angle and little is mirrored either way.
- `camera-sun.json`: from the east shore towards the low sun's path on the water, west and a degree south (the direction above) — the glitter, which the top's share weighs too, crossing the band.
- `camera-mirror.json`: low on the north-west shore, aimed south-east where the far bank's mirror image meets its shore under the oak — whether the reflection runs to the waterline or fades out before it.
- `camera-far.json`: from farther back on the north-west, the pool a small part of the frame — whether the band reads at a distance at all.

## Flying it

As W373's captures fly it (the owner's settings, [pool-under-trees](../pool-under-trees/README.md)'s), at each value of the setting (`baked`, `both`, `neither` and W375's `mirror`), the default included by name:

```powershell
<bin>\engine-view.exe --scene content\test-scenes\still-pool-pair\live.json --camera-path content\test-scenes\still-pool-pair\camera-across.json --ddc <ddc> --materials content\materials --offscreen --audio off --width 3840 --height 2160 --raster rt --shadows rt --tunable renderer.shadow.micromaps=true --tunable renderer.gi.mode=bounce --tunable renderer.gi.guide=true --tunable renderer.gi.memory=true --tunable renderer.reconstruction.accumulation=on --tunable renderer.water.shore_fade=baked --frames 240 --capture live-across-baked.png --capture-every 240
```

The in-run picture is `live-across-baked-239.png`, frame 239, drawn at that frame; `--capture` alone also writes `live-across-baked.png` after the run, which the captures do not take. `live.json` at `mirror` is the default's picture by construction ([the margin's page](../../../docs/experiments/still-water-margin-grounding.md#the-third-value-mirror)), so `mirror` is judged on `baked.json`.
