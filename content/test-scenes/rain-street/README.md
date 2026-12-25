# rain-street

**Rain in a street, and none under a porch** (roadmap W407; [precipitation](../../../docs/subsystems/precipitation.md)). Heavy rain (10 mm/h) with a 3 m/s wind along the street, to +x.

- **The street**: the [wind street](../wind-street/README.md)'s two rows of blocks and its unit cube, `../wind-street/block.gltf`: 16 m wide, z from −8 to 8, with nothing else of that scene.
- **The porch**: a slab 8 by 4 m with its underside at 3 m, against the north row (x −4 to 4, z 4 to 8), on two posts. Its geometry shelters because it is geometry: nothing in the file says roof.
- **Two lamps**: one over the street at (7, −2), where the rain shows, and one under the porch, whose light no drop is there to catch.
- **The camera path**: two seconds under the porch looking out, two walking into the rain, two held in the open looking back.

The rain draws only with `--tunable precipitation.rain=true`: it is off by default. The sky has no clouds of its own to rain from: fly it near dusk (`--time-of-day 19.5`), when the lamps count. The rain takes no share of the sun (`rain.sun` is 0).
