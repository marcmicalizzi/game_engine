# wind-street

**The wind field first seen** (roadmap W215; [the wind at a place](../../../docs/subsystems/gfx.md#the-wind-at-a-place); [the design](../../../docs/experiments/wind-field-proposal.md)): a street between two rows of blocks along the wind and a lone block with a lee, oaks along the street, behind the lone block and in the open, and a pool in the lee and one in the open (the Toronto proof of concept's G-T72: a sheltered pool glassy while the open water chops). The scene's wind blows **to +x** at 8 m/s over ground of roughness 0.5 m (a town's), and asks for its field (`sky.wind.field`: 4 m cells, slices at 2 m and 6 m, a 32 m margin).

- **The street**: two rows of blocks 80 m long, 20 m deep and 12 m high either side of a street 16 m wide (z from −8 to 8), along the wind. Each is `block.gltf`, a unit cube scaled to its size, its instance declaring its collision box as the unit cube's (`half_extents` 0.5, about the cube's centre): the plain form.
- **The lone block**: 20 by 12 by 20 m at (70, 60), `tower-block.gltf` — the same cube under a node that scales and seats it, so the mesh is in metres at scale 1 and its box is declared in metres (`half_extents` [10, 6, 10] about [0, 6, 0]): the form an exporter writes a building in.
- **The oaks** (`content/flora/oak.flora.json` at 0.6): three along the street at x −20, 0 and 20; one 6 m behind the lone block's lee face at (86, 64); one in the open at (20, −55).
- **The pools**: two circles of 5 m in basins of the ground, the lee pool at (94, 58), in the lone block's cavity, the open pool at (50, −55). Both follow the scene's wind.
- **The sky**: day 140 at 43.65 N (Toronto's latitude).
- **The camera path** (`camera-path.json`): held at 1.7 m south-east of the street's mouth looking north-west, the open pool and oak in front, the street beyond, the lone block with its lee oak and pool at the right.

What the cases count (`systems/water/tests/wind_street_tests.cpp`) and what the model does not show yet are on [the wind field's page](../../../docs/subsystems/wind_field.md#the-wind-at-a-place-as-it-is-read). Every box is a declared collision box: an instance colliding by its mesh is no obstacle to the field yet (W216).
