# Lawn recipes (G238)

Four mown lawns for the sward solver, each a recipe `tools/sward-cook.ps1` cooks into the meadow
fixture's layout (a field and a trail) outside the checkout:

```powershell
pwsh tools/sward-cook.ps1 -Recipe content/test-scenes/lawn/guelph-sun.flora.json -Out $env:ENGINE_LOCAL_ROOT/sward/<date>/lawn-sun
```

| Recipe | Kinds, by share of crowns | Cut |
|---|---|---|
| `bluegrass` | Kentucky bluegrass alone | 7.5 cm |
| `guelph-sun` | bluegrass 0.6, perennial ryegrass 0.2, red fescue 0.2 | 7.5 cm |
| `guelph-shade` | chewings fescue 0.6, bluegrass 0.2, ryegrass 0.2 | 7.5 cm |
| `sports` | bluegrass 0.8, ryegrass 0.15, annual bluegrass 0.05 | 4 cm |

Guelph's sun and shade mixes are a label's figures taken as shares of the standing lawn (**chosen**:
no established composition was read, and by seed count the ryegrass of a label is far fewer);
the sports mix is Penn State's bluegrass and ryegrass range at its middle with annual bluegrass as
the colonist the extension pages name; 7.5 cm is Guelph's and Brampton's cut and 4 cm an athletic
field's. The kinds, the sources and the choices are in
[a lawn of several kinds](../../../docs/experiments/grass-kinds.md#9-a-lawn-of-several-kinds-g238).

Stand on the field at 1.7 m with the sun low and compare `bluegrass` with `guelph-sun`.
A blade's own shade is drawn with `renderer.sward.vertex_shade` on (G245, off by default), the same
range for every kind, so the kinds do not differ in colour yet; a lawn's own density is
G246's. Its own band is `tools/sward-cook.ps1 -HandoffLeafPx 1` (off by default;
[the pictures it waits for](../../../docs/experiments/sward-band-by-leaf-width.md#what-decides-the-default)). No generated image, mesh or capture belongs here.