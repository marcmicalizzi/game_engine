# scene-facts

The smallest scene whose facts record has something to say by region (roadmap R378;
[renderer](../../../docs/subsystems/renderer.md), "The scene's facts at the content build";
[ADR-0087](../../../docs/adr/0087-a-scenes-pipelines-are-made-before-its-first-frame.md)). Three glTF files of one triangle
each, one material each, written by hand and committed:

| File | Material | Fact |
|---|---|---|
| `plain.gltf` | `{}` | none |
| `stochastic.gltf` | `extras.sampling` `"stochastic"` | `stochastic` |
| `specular.gltf` | `KHR_materials_ior` `ior` 2.0 | `specular` |

The scene is a world of 32 m tiles with no terrain, so its own three instances are the run the
world streams, each filed under the tile its translation is in and the region of four tiles a
side that tile is in, floored on both sides of zero:

| Instance | Translation (m) | Tile | Region |
|---|---|---|---|
| plain | (10, 10) | (0, 0) | (0, 0) |
| stochastic | (200, 40) | (6, 1) | (1, 0) |
| specular | (-40, -10) | (-2, -1) | (-1, -1) |

```powershell
build/msvc-debug/bin/engine-content facts content/test-scenes/scene-facts/scene.json --ddc <dir>
```

writes `<dir>/scene-facts/<key>.json`, whose `facts` are `["specular","stochastic"]`, whose
`resident` is empty (every mesh is placed by the streamed run alone) and whose `regions` are
`(-1,-1)` with `specular` and `(1,0)` with `stochastic`; the plain mesh's region has no fact and
is not listed. `apps/engine_content/tests/facts_tests.cpp` runs it and holds those lines.
