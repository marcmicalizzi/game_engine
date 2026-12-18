# A dense fine sward on a slope (R397)

What the primary rays pay for on a dense fine-leaved sward (roadmap R397): the forest proof of
concept's two hillside marks, where `trace` read 24 and 29 ms of a 65 and 75 ms span, in small.
One sward painted whole over a hillside, one standing pose held, and three levers beside it, each
flown as an interleaved pair against the same base at 3840x2160 under the owner's settings.

Like [the meadow](../meadow/README.md) this is a **cook template**: `scene.json` names a heightfield,
a density paint, a ground layer and a sward family that the cook below writes beside a copy of it,
outside the checkout. Nothing it names is in the repository, and nothing in this folder is
generated.

## The ground and the pose

`engine-content terrain-synth --kind ridge --size 129 --spacing-mm 1000 --origin-mm -64000,-64000`
with the header's `vertical_mm_per_unit` set to 250: the ridge's 40 units stand 10 m, its shoulder
reaching about 31 degrees at its steepest, on ground rising 1.5 m across the 128 m grid
(`synth_heightfield`, `domain/tileset`). The ridge's line runs through the origin along
x = -z / 4. The paint is whole (every texel 255), so the sward covers the hill.

`camera-path.json` holds one pose for 20 s: a standing eye 1.7 m over the ground at (24, 0.9, 0)
on the east flank, looking up it at the ground 12 m away: the hill rises about 6 m in those 12 m,
26 degrees on average and 30 at the line, from 10 under the feet. The near band is the grass from
the feet to that line.

## The recipes

All three are `tall-sod-crown` (G256, [the meadow's](../meadow/tall-sod-crown.flora.json)): red
fescue at 16,384 leaves a square metre as one-triangle slivers with a coarse sliver a crown, the
dense fine-leaved sward G265 measured, with its floor named so the base does not move when the
engine's own default does.

| Recipe | Lever |
|---|---|
| `crown-2.5.flora.json` | the base: the leaf floor at 2.5 mm, G265's |
| `crown-5.flora.json` | the leaves halved at the same cover: the floor at 5 mm (G298), half the near leaves, each twice as wide |
| `crown-half.flora.json` | the cover halved at the same leaf width: `density` 0.5 at 2.5 mm |

The fourth lever is the cut: the base flown at `--lod 2` against `--lod 1`, every cluster's cut one
doubling of its error coarser, which on this scene is almost all the sward's near patch.

## Cooking it

From a checkout with `msvc-release` built, one folder a recipe:

```powershell
$bin = 'build/msvc-release/bin'
foreach ($name in 'crown-2.5', 'crown-5', 'crown-half') {
  $out = "$env:ENGINE_LOCAL_ROOT/dense-slope/$name"; $patch = "$out/d100-v0"
  New-Item -ItemType Directory -Force $patch | Out-Null
  $p = Get-Content "content/test-scenes/dense-slope/$name.flora.json" -Raw | ConvertFrom-Json -AsHashtable
  $p.sward.seed = 8801; $p.sward.variant = 0
  $p | ConvertTo-Json -Depth 10 | Set-Content "$patch/patch.flora.json"
  & "$bin/engine-content" flora "$patch/patch.flora.json" "$patch/patch.clusters" --no-materials --sward-assets $patch
  & "$bin/engine-content" terrain-synth "$out/ground.json" --kind ridge --size 129 --spacing-mm 1000 --origin-mm -64000,-64000 --seed 0
  $h = Get-Content "$out/ground.json" -Raw | ConvertFrom-Json; $h.vertical_mm_per_unit = 250
  $h | ConvertTo-Json -Depth 10 | Set-Content "$out/ground.json"
  Add-Type -AssemblyName System.Drawing   # density.png: 257 x 257, every texel 255
  $png = [Drawing.Bitmap]::new(257, 257)
  for ($z = 0; $z -lt 257; ++$z) { for ($x = 0; $x -lt 257; ++$x) { $png.SetPixel($x, $z, [Drawing.Color]::White) } }
  $png.Save("$out/density.png", [Drawing.Imaging.ImageFormat]::Png); $png.Dispose()
  # The sward layer takes the bake's far colour, as the meadow's cook does.
  $s = Get-Content content/test-scenes/dense-slope/scene.json -Raw | ConvertFrom-Json -AsHashtable
  $s.terrain.materials.layers[1].far_color = (Get-Content "$patch/provenance.json" -Raw | ConvertFrom-Json).far_color_linear
  $s | ConvertTo-Json -Depth 30 | Set-Content "$out/scene.json"
  Copy-Item content/test-scenes/dense-slope/camera-path.json $out
  & "$bin/engine-content" terrain-masks "$out/scene.json" --ddc "$out/ddc"
}
```

and flown offscreen at the owner's settings with `--terrain-far 0`, `--time-of-day 15` and
`--time-rate 0`. The flights, their interleaving and their reduction are kept with the measurement
outside the repository; what they found goes on [the sward's page](../../../docs/experiments/grass-sward.md).
