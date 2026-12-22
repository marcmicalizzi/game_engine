# Stands of eleven grasses (G240)

One sward recipe a species: false oat-grass, timothy, big and little bluestem, Indiangrass,
switchgrass, marram, bluebunch wheatgrass, Idaho fescue, reed canary grass and Pennsylvania sedge.
The twelfth of the row, tussock cottongrass, has no recipe: no source read gives its leaf's length.
Written as text on 2026-12-22 and not cooked yet.

Cook them all, each as an 8 m stand near and as cards, and capture every stand from three eyes:

```powershell
pwsh tools/sward-showcase.ps1 -Kinds -Preset msvc-release -Out $env:ENGINE_LOCAL_ROOT/sward/<date>/kinds -Capture
```

Every leaf is drawn 8 mm wide at its mean, the engine's default. Idaho fescue, marram and Pennsylvania
sedge are far finer, so cook the other side too, at 5 mm, with `-LeafFloorMm 5` and another `-Out`.

The first run writes `row.scene.json`, a 20 m stand of every species side by side in the order of
their names, 4 m apart, and `row.camera.json`, a second at each from a standing eye with a marker
named after it. It is not captured by the script:

```powershell
$k = "$env:ENGINE_LOCAL_ROOT/sward/<date>/kinds"
pwsh tools/gpu-lock.ps1 run -Purpose 'G240 stands' -Exec "& build/msvc-release/bin/engine-view.exe --scene $k/row.scene.json --camera-path $k/row.camera.json --ddc $k/ddc --offscreen --width 1920 --height 1080 --frames 301 --marker-captures $k/row-captures --time-rate 0 --time-of-day 12"
```

One recipe over the meadow's field and trail instead:

```powershell
pwsh tools/sward-cook.ps1 -Recipe content/test-scenes/grass-kinds/little_bluestem.flora.json -Out $env:ENGINE_LOCAL_ROOT/sward/<date>/little-bluestem
```

`showcase.json` gives each stand's triangles, the geometry its container brings and its card
textures' bytes. The species' numbers, their sources, what each recipe chose and what the stands do not
show (no culm and no head yet, so the tall prairie grasses stand at their leaves' length) are in
[the eleven grasses](../../../docs/experiments/grass-kinds-profiles.md). No generated image, mesh or
capture belongs here.
