# willow-shallows

Twelve willows (`content/flora/willow.flora.json`) in two rows across the shore of [beach-swell](../beach-swell/README.md)'s bay: the same ground, sky, light air and storm's swell, its boulders left out, and the trees from x = -36 m on the dry sand to x = -6 m in the shallows, at z = -8 and 8 m. It is the scene whose swaying trees stand in water (roadmap W182; [flora](../../../docs/subsystems/flora.md#motion-under-water)): with `renderer.flora.water` on, the parts of a willow standing in the bay lean and swing with the swell the bay draws there, its way and its phase from the same arrival field as the crests beside it.

Which willows stand wet is the generated ground's, not a number written here. A flight reads it from engine-view's report: `flora.water.trees` is the swaying trees, `wet` those standing in water, `drawn` those under the bay's train, and `asks` the questions put to the host over the run (each tree once). A run whose `wet` is 0 measured nothing.

Everything it names is generated or tracked: the trees are solved from the tracked species file and built through the derived-data cache, and the ground and the bay are generated at load.

```powershell
build/msvc-release/bin/engine-view --scene content/test-scenes/willow-shallows/scene.json --tunable renderer.flora.water=true --report report.json
```

The camera path stands on the sand behind the rows, looks out across them into the bay, and walks along the waterline past their feet.
